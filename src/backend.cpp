#include "backend.h"

#include "pageprovider.h"
#include "filepicker.h"

#include <QClipboard>
#include <QFileInfo>
#include <QDir>
#include <QGuiApplication>
#include <QSaveFile>
#include <QScopeGuard>
#include <QUrl>
#include <QVariantMap>

#include <poppler-annotation.h>
#include <poppler-form.h>
#include <poppler-qt6.h>

#include <algorithm>

namespace {

// Poppler's Qt6 annotation geometry is normalized to the page with the origin
// at the top-left — the same convention as the app's text boxes and QML
// drawing. (Form field rects are the exception: they read bottom-left, which
// PageView.qml flips.) Markup quads therefore pass through unchanged; the
// rendered-output test in omadoc_tests.cpp keeps the convention pinned.

QString markupKind(Poppler::HighlightAnnotation::HighlightType type) {
    switch (type) {
    case Poppler::HighlightAnnotation::Underline:
        return QStringLiteral("underline");
    case Poppler::HighlightAnnotation::Squiggly:
        return QStringLiteral("squiggly");
    case Poppler::HighlightAnnotation::StrikeOut:
        return QStringLiteral("strikeout");
    case Poppler::HighlightAnnotation::Highlight:
        return QStringLiteral("highlight");
    }
    return QStringLiteral("highlight");
}

} // namespace

Backend::Backend(PageProvider *pages, FilePicker *filePicker, QObject *parent)
    : QObject(parent), m_pageProvider(pages), m_filePicker(filePicker) {
    connect(m_filePicker, &FilePicker::openSelected, this, &Backend::openFile);
    connect(m_filePicker, &FilePicker::saveSelected, this, &Backend::saveCopy);
    connect(m_filePicker, &FilePicker::failed, this, &Backend::setNotice);
}

Backend::~Backend() = default;

QString Backend::fileName() const {
    return m_path.isEmpty() ? QString() : QFileInfo(m_path).fileName();
}

QString Backend::passwordFileName() const {
    return m_pendingPath.isEmpty() ? QString() : QFileInfo(m_pendingPath).fileName();
}

bool Backend::canSave() const {
    if (!m_document || !m_dirty)
        return false;
    // Form edits need the AcroForm permission; markup annotations are saved
    // through the same PDFConverter and only need the document to be writable,
    // which addMarkup already checked when it accepted them.
    return m_document->okToFillForm() || !m_markups.empty();
}

QUrl Backend::defaultSaveUrl() const {
    if (m_path.isEmpty())
        return {};
    const QFileInfo source(m_path);
    const QString name = source.completeBaseName() + QStringLiteral("-filled.pdf");
    return QUrl::fromLocalFile(source.absoluteDir().filePath(name));
}

void Backend::openPicker() {
    if (m_filePicker)
        m_filePicker->openPdf();
}

void Backend::savePicker() {
    if (canSave() && m_filePicker)
        m_filePicker->savePdf(defaultSaveUrl());
}

qreal Backend::pageWidth(int index) const {
    return index >= 0 && index < pageCount() ? m_pageSizes[size_t(index)].width() : 0;
}

qreal Backend::pageHeight(int index) const {
    return index >= 0 && index < pageCount() ? m_pageSizes[size_t(index)].height() : 0;
}

QVariantList Backend::formFieldsForPage(int page) const {
    QVariantList result;
    for (size_t i = 0; i < m_forms.size(); ++i) {
        const auto &entry = m_forms[i];
        if (entry.page != page || !entry.field || !entry.field->isVisible())
            continue;

        const QRectF rect = entry.field->rect();
        QVariantMap item{
            {QStringLiteral("id"), int(i)},
            {QStringLiteral("name"), entry.field->uiName()},
            {QStringLiteral("x"), rect.x()},
            {QStringLiteral("y"), rect.y()},
            {QStringLiteral("width"), rect.width()},
            {QStringLiteral("height"), rect.height()},
            {QStringLiteral("readOnly"), entry.field->isReadOnly() || !m_document->okToFillForm()},
            {QStringLiteral("type"), QStringLiteral("signature")},
            {QStringLiteral("value"), QString()},
            {QStringLiteral("choices"), QStringList()},
            {QStringLiteral("choice"), -1},
        };

        if (auto *text = dynamic_cast<Poppler::FormFieldText *>(entry.field.get())) {
            item[QStringLiteral("type")] = QStringLiteral("text");
            item[QStringLiteral("value")] = text->text();
        } else if (auto *choice = dynamic_cast<Poppler::FormFieldChoice *>(entry.field.get())) {
            item[QStringLiteral("type")] = QStringLiteral("choice");
            item[QStringLiteral("choices")] = choice->choices();
            item[QStringLiteral("editable")] = choice->choiceType() == Poppler::FormFieldChoice::ComboBox && choice->isEditable();
            const QList<int> current = choice->currentChoices();
            item[QStringLiteral("choice")] = current.isEmpty() ? -1 : current.constFirst();
            if (choice->choiceType() == Poppler::FormFieldChoice::ComboBox && choice->isEditable())
                item[QStringLiteral("value")] = choice->editChoice();
        } else if (auto *button = dynamic_cast<Poppler::FormFieldButton *>(entry.field.get())) {
            item[QStringLiteral("type")] = button->buttonType() == Poppler::FormFieldButton::Push
                ? QStringLiteral("push")
                : button->buttonType() == Poppler::FormFieldButton::Radio
                    ? QStringLiteral("radio") : QStringLiteral("button");
            item[QStringLiteral("value")] = button->state();
            item[QStringLiteral("caption")] = button->caption();
        }
        result.append(item);
    }
    return result;
}

QVariant Backend::formFieldValue(int index) const {
    if (index < 0 || size_t(index) >= m_forms.size())
        return {};
    const Poppler::FormField *field = m_forms[size_t(index)].field.get();
    if (const auto *text = dynamic_cast<const Poppler::FormFieldText *>(field))
        return text->text();
    if (const auto *choice = dynamic_cast<const Poppler::FormFieldChoice *>(field)) {
        if (choice->choiceType() == Poppler::FormFieldChoice::ComboBox && choice->isEditable())
            return choice->editChoice();
        const QList<int> current = choice->currentChoices();
        return current.isEmpty() ? -1 : current.constFirst();
    }
    if (const auto *button = dynamic_cast<const Poppler::FormFieldButton *>(field))
        return button->state();
    return {};
}

const std::vector<Backend::TextBoxEntry> &Backend::textBoxes(int page) {
    static const std::vector<TextBoxEntry> empty;
    if (page < 0 || size_t(page) >= m_pages.size())
        return empty;
    const size_t index = size_t(page);
    if (m_textBoxes.size() != m_pages.size()) {
        m_textBoxes.assign(m_pages.size(), {});
        m_textBoxesLoaded.assign(m_pages.size(), 0);
    }
    if (!m_textBoxesLoaded[index]) {
        const QSizeF size = m_pageSizes[index];
        std::vector<TextBoxEntry> entries;
        for (const auto &box : m_pages[index]->textList()) {
            const QRectF rect = box->boundingBox();
            if (rect.isEmpty())
                continue;
            // Poppler reports text boxes top-down in points; normalize by the
            // page size so QML can scale them against the drawn page.
            entries.push_back({QRectF(rect.x() / size.width(), rect.y() / size.height(),
                                      rect.width() / size.width(), rect.height() / size.height()),
                               box->text()});
        }
        m_textBoxes[index] = std::move(entries);
        m_textBoxesLoaded[index] = 1;
    }
    return m_textBoxes[index];
}

QVariantList Backend::textBoxesForPage(int page) {
    QVariantList result;
    for (const auto &entry : textBoxes(page)) {
        result.append(QVariantMap{
            {QStringLiteral("x"), entry.rect.x()},
            {QStringLiteral("y"), entry.rect.y()},
            {QStringLiteral("width"), entry.rect.width()},
            {QStringLiteral("height"), entry.rect.height()},
            {QStringLiteral("text"), entry.text},
        });
    }
    return result;
}

QVariantList Backend::markupsForPage(int page) const {
    QVariantList result;
    for (const auto &markup : m_markups) {
        if (markup.page != page)
            continue;
        QVariantList quads;
        for (const QRectF &quad : markup.quads)
            quads.append(QVariantMap{
                {QStringLiteral("x"), quad.x()},
                {QStringLiteral("y"), quad.y()},
                {QStringLiteral("width"), quad.width()},
                {QStringLiteral("height"), quad.height()},
            });
        result.append(QVariantMap{
            {QStringLiteral("kind"), markup.kind},
            {QStringLiteral("color"), markup.color},
            {QStringLiteral("quads"), quads},
        });
    }
    return result;
}

QString Backend::textInRects(int page, const QVariantList &rects) {
    QList<QRectF> selected;
    for (const auto &value : rects) {
        const QRectF rect = value.toRectF();
        if (!rect.isEmpty())
            selected.append(rect);
    }
    if (selected.isEmpty())
        return {};

    QString text;
    qreal lastBottom = -1;
    for (const auto &entry : textBoxes(page)) {
        bool hit = false;
        for (const QRectF &rect : selected)
            if (entry.rect.intersects(rect)) {
                hit = true;
                break;
            }
        if (!hit)
            continue;
        // A box whose top sits clearly below the previous one starts a new
        // line; boxes on the same line just gain a separator.
        if (!text.isEmpty())
            text += (lastBottom >= 0 && entry.rect.y() > lastBottom + entry.rect.height() * 0.5)
                ? QLatin1Char('\n') : QLatin1Char(' ');
        text += entry.text;
        lastBottom = entry.rect.y();
    }
    return text;
}

QList<QRectF> Backend::markupQuadsForRects(int page, const QVariantList &rects) {
    if (page < 0 || size_t(page) >= m_pages.size() || rects.isEmpty())
        return {};
    QList<QRectF> selected;
    for (const auto &value : rects) {
        const QRectF rect = value.toRectF();
        if (!rect.isEmpty())
            selected.append(rect);
    }
    if (selected.isEmpty())
        return {};

    // A markup quad hugs a run of text, so the selection's quads are the text
    // boxes it covers, clipped to what the user actually dragged over. An
    // empty patch of page marks up nothing.
    QList<QRectF> quads;
    for (const auto &entry : textBoxes(page)) {
        for (const QRectF &rect : selected) {
            const QRectF clipped = entry.rect.intersected(rect);
            if (clipped.isEmpty())
                continue;
            quads.append(clipped);
            break;
        }
    }
    return quads;
}

bool Backend::addMarkup(int page, const QVariantList &rects, const QString &kind,
                        const QColor &color) {
    if (!m_document || page < 0 || size_t(page) >= m_pages.size())
        return false;
    Poppler::HighlightAnnotation::HighlightType type;
    if (kind == QLatin1String("underline"))
        type = Poppler::HighlightAnnotation::Underline;
    else if (kind == QLatin1String("squiggly"))
        type = Poppler::HighlightAnnotation::Squiggly;
    else if (kind == QLatin1String("strikeout"))
        type = Poppler::HighlightAnnotation::StrikeOut;
    else if (kind == QLatin1String("highlight"))
        type = Poppler::HighlightAnnotation::Highlight;
    else
        return false;

    const QList<QRectF> quads = markupQuadsForRects(page, rects);
    if (quads.isEmpty())
        return false;

    QList<Poppler::HighlightAnnotation::Quad> popplerQuads;
    QRectF boundary;
    for (const QRectF &quad : quads) {
        const QRectF &popplerQuad = quad;
        Poppler::HighlightAnnotation::Quad point;
        point.points[0] = popplerQuad.topLeft();
        point.points[1] = popplerQuad.topRight();
        point.points[2] = popplerQuad.bottomRight();
        point.points[3] = popplerQuad.bottomLeft();
        point.capStart = false;
        point.capEnd = false;
        point.feather = 0.1;
        popplerQuads.append(point);
        boundary = boundary.isNull() ? popplerQuad : boundary.united(popplerQuad);
    }

    Poppler::HighlightAnnotation annotation;
    annotation.setHighlightType(type);
    annotation.setBoundary(boundary);
    annotation.setHighlightQuads(popplerQuads);
    Poppler::Annotation::Style style;
    style.setColor(color.isValid() ? color : QColor(Qt::yellow));
    annotation.setStyle(style);
    m_pages[size_t(page)]->addAnnotation(&annotation);

    Markup markup;
    markup.page = page;
    markup.kind = kind;
    markup.color = style.color();
    markup.quads = quads;
    m_markups.push_back(std::move(markup));
    m_dirty = true;
    ++m_markupRevision;
    emit dirtyChanged();
    emit markupsChanged();
    return true;
}

void Backend::copyText(const QString &text) {
    if (!text.isEmpty())
        QGuiApplication::clipboard()->setText(text);
}

bool Backend::openFile(const QUrl &url) {
    clearPasswordRequest();
    const QString path = url.isLocalFile() ? url.toLocalFile() : url.toString();
    if (!QFileInfo(path).isFile()) {
        setNotice(tr("Can't find %1.").arg(QFileInfo(path).fileName()));
        return false;
    }

    auto document = Poppler::Document::load(path);
    if (!document) {
        setNotice(tr("%1 isn't a PDF Omadoc can read.").arg(QFileInfo(path).fileName()));
        return false;
    }
    if (document->isLocked()) {
        m_pendingDocument = std::move(document);
        m_pendingPath = QFileInfo(path).absoluteFilePath();
        setNotice({});
        emit passwordRequiredChanged();
        return false;
    }
    return useDocument(path, std::move(document));
}

bool Backend::unlockDocument(QString password) {
    if (!m_pendingDocument)
        return false;
    QByteArray passwordBytes = password.toLatin1();
    const auto clearPasswordBytes = qScopeGuard([&] {
        std::fill(passwordBytes.begin(), passwordBytes.end(), '\0');
    });
    password.fill(QChar::Null);
    password.clear();
    m_pendingDocument->unlock(passwordBytes, passwordBytes);
    const bool unlocked = !m_pendingDocument->isLocked();
    if (!unlocked) {
        setPasswordError(tr("That password didn't unlock the PDF. Try again."));
        return false;
    }

    QByteArray renderPassword = passwordBytes;
    auto document = std::move(m_pendingDocument);
    const QString path = m_pendingPath;
    clearPasswordRequest();
    return useDocument(path, std::move(document), std::move(renderPassword));
}

void Backend::cancelPasswordRequest() {
    clearPasswordRequest();
}

void Backend::clearPasswordRequest() {
    if (!m_pendingDocument && m_pendingPath.isEmpty() && m_passwordError.isEmpty())
        return;
    m_pendingDocument.reset();
    m_pendingPath.clear();
    setPasswordError({});
    emit passwordRequiredChanged();
}

void Backend::setPasswordError(const QString &error) {
    if (m_passwordError == error)
        return;
    m_passwordError = error;
    emit passwordErrorChanged();
}

bool Backend::useDocument(const QString &path, std::unique_ptr<Poppler::Document> document,
                          QByteArray renderPassword) {
    const auto clearRenderPassword = qScopeGuard([&] {
        std::fill(renderPassword.begin(), renderPassword.end(), '\0');
    });
    if (document->numPages() <= 0) {
        setNotice(tr("%1 has no pages.").arg(QFileInfo(path).fileName()));
        return false;
    }

    document->setRenderHint(Poppler::Document::Antialiasing);
    document->setRenderHint(Poppler::Document::TextAntialiasing);
    std::vector<std::unique_ptr<Poppler::Page>> pages;
    std::vector<FormEntry> forms;
    std::vector<Markup> markups;
    std::vector<QSizeF> pageSizes;
    pages.reserve(size_t(document->numPages()));
    pageSizes.reserve(size_t(document->numPages()));
    for (int i = 0; i < document->numPages(); ++i) {
        auto page = document->page(i);
        if (!page) {
            setNotice(tr("Can't read page %1.").arg(i + 1));
            return false;
        }
        pageSizes.push_back(page->pageSizeF());
        auto fields = page->formFields();
        for (auto &field : fields)
            forms.push_back({i, std::move(field)});
        // Markup annotations the file already carries join the session's own,
        // drawn by the page overlay so they follow the theme like the rest.
        for (const auto &annotation : page->annotations()) {
            const auto *highlight = dynamic_cast<Poppler::HighlightAnnotation *>(annotation.get());
            if (highlight && highlight->subType() == Poppler::Annotation::AHighlight) {
                QList<QRectF> quads;
                for (const auto &quad : highlight->highlightQuads()) {
                    const QPolygonF polygon({quad.points[0], quad.points[1], quad.points[2],
                                             quad.points[3]});
                    const QRectF rect = polygon.boundingRect();
                    if (!rect.isEmpty())
                        quads.append(rect);
                }
                if (!quads.isEmpty()) {
                    Markup markup;
                    markup.page = i;
                    markup.kind = markupKind(highlight->highlightType());
                    markup.color = highlight->style().color();
                    markup.quads = quads;
                    markups.push_back(std::move(markup));
                }
            }
        }
        pages.push_back(std::move(page));
    }

    resetDocument();
    m_document = std::move(document);
    m_path = QFileInfo(path).absoluteFilePath();
    m_pageSizes = std::move(pageSizes);
    m_pages = std::move(pages);
    m_forms = std::move(forms);
    m_markups = std::move(markups);

    ++m_generation;
    m_currentPage = 0;
    if (m_pageProvider)
        m_pageProvider->setDocument(m_path, m_generation, renderPassword);
    m_dirty = false;
    setNotice({});
    emit documentChanged();
    emit currentPageChanged();
    emit dirtyChanged();
    emit formsChanged();
    emit markupsChanged();
    return true;
}

void Backend::setCurrentPage(int page) {
    if (page < 0 || page >= pageCount() || m_currentPage == page)
        return;
    m_currentPage = page;
    emit currentPageChanged();
}

bool Backend::search(const QString &text) {
    if (text.trimmed().isEmpty() || m_pages.empty())
        return false;
    for (int offset = 0; offset < pageCount(); ++offset) {
        const int pageIndex = (m_currentPage + offset) % pageCount();
        const QList<QRectF> matches = m_pages[size_t(pageIndex)]->search(
            text, Poppler::Page::IgnoreCase);
        if (!matches.isEmpty()) {
            setCurrentPage(pageIndex);
            setNotice({});
            return true;
        }
    }
    setNotice(tr("No match for “%1”.").arg(text));
    return false;
}

void Backend::setFormText(int index, const QString &value) {
    Poppler::FormField *field = nullptr;
    if (!formField(index, &field))
        return;
    auto *text = dynamic_cast<Poppler::FormFieldText *>(field);
    if (!text || text->isReadOnly() || !m_document->okToFillForm() || text->text() == value)
        return;
    text->setText(value);
    markFormChanged();
}

void Backend::setFormChoice(int index, int choiceIndex) {
    Poppler::FormField *field = nullptr;
    if (!formField(index, &field))
        return;
    auto *choice = dynamic_cast<Poppler::FormFieldChoice *>(field);
    if (!choice || choice->isReadOnly() || !m_document->okToFillForm())
        return;
    const QList<int> current = choice->currentChoices();
    if (current.size() == 1 && current.constFirst() == choiceIndex)
        return;
    choice->setCurrentChoices(choiceIndex < 0 ? QList<int>{} : QList<int>{choiceIndex});
    markFormChanged(true);
}

void Backend::setFormChoiceText(int index, const QString &value) {
    Poppler::FormField *field = nullptr;
    if (!formField(index, &field))
        return;
    auto *choice = dynamic_cast<Poppler::FormFieldChoice *>(field);
    if (!choice || choice->isReadOnly() || !choice->isEditable() || !m_document->okToFillForm() || choice->editChoice() == value)
        return;
    choice->setEditChoice(value);
    markFormChanged(true);
}

void Backend::setFormButton(int index, bool value) {
    Poppler::FormField *field = nullptr;
    if (!formField(index, &field))
        return;
    auto *button = dynamic_cast<Poppler::FormFieldButton *>(field);
    if (!button || button->isReadOnly() || !m_document->okToFillForm() || button->state() == value)
        return;
    button->setState(value);
    markFormChanged(true);
}

bool Backend::saveCopy(const QUrl &url) {
    if (!canSave() || !url.isLocalFile())
        return false;
    const QString target = QFileInfo(url.toLocalFile()).absoluteFilePath();
    if (target == m_path) {
        setNotice(tr("Save a filled copy under a new name. The original stays unchanged."));
        return false;
    }

    QSaveFile output(target);
    output.setDirectWriteFallback(false);
    if (!output.open(QIODevice::WriteOnly)) {
        setNotice(tr("Can't save the PDF: %1").arg(output.errorString()));
        return false;
    }
    auto converter = m_document->pdfConverter();
    if (!converter) {
        output.cancelWriting();
        setNotice(tr("Can't save this PDF with its changes."));
        return false;
    }
    converter->setOutputDevice(&output);
    converter->setPDFOptions(Poppler::PDFConverter::WithChanges);
    if (!converter->convert() || !output.commit()) {
        output.cancelWriting();
        setNotice(tr("Can't save the PDF: %1").arg(output.errorString()));
        return false;
    }
    m_dirty = false;
    emit dirtyChanged();
    setNotice(tr("Filled copy saved."));
    return true;
}

void Backend::clearNotice() {
    setNotice({});
}

bool Backend::formField(int index, Poppler::FormField **field) {
    if (!m_document || !m_document->okToFillForm() || index < 0 || size_t(index) >= m_forms.size())
        return false;
    *field = m_forms[size_t(index)].field.get();
    return *field != nullptr;
}

void Backend::setNotice(const QString &notice) {
    if (m_notice == notice)
        return;
    m_notice = notice;
    emit noticeChanged();
}

void Backend::markFormChanged(bool refreshFormValues) {
    m_dirty = true;
    emit dirtyChanged();
    if (refreshFormValues) {
        ++m_formsRevision;
        emit formsChanged();
    }
}

void Backend::resetDocument() {
    m_forms.clear();
    m_pages.clear();
    m_pageSizes.clear();
    m_textBoxes.clear();
    m_textBoxesLoaded.clear();
    m_markups.clear();
    m_document.reset();
    m_path.clear();
    m_currentPage = 0;
    m_dirty = false;
}
