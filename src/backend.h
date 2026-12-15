#pragma once

#include <QObject>
#include <QColor>
#include <QRectF>
#include <QSizeF>
#include <QString>
#include <QUrl>
#include <QVariant>
#include <QVariantList>

#include <memory>
#include <vector>

namespace Poppler {
class Document;
class FormField;
class Page;
}

class PageProvider;
class FilePicker;

class Backend : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool hasDocument READ hasDocument NOTIFY documentChanged)
    Q_PROPERTY(QString fileName READ fileName NOTIFY documentChanged)
    Q_PROPERTY(int pageCount READ pageCount NOTIFY documentChanged)
    Q_PROPERTY(int currentPage READ currentPage NOTIFY currentPageChanged)
    Q_PROPERTY(int generation READ generation NOTIFY documentChanged)
    Q_PROPERTY(bool dirty READ dirty NOTIFY dirtyChanged)
    Q_PROPERTY(bool canSave READ canSave NOTIFY dirtyChanged)
    Q_PROPERTY(int markupRevision READ markupRevision NOTIFY markupsChanged)
    Q_PROPERTY(bool passwordRequired READ passwordRequired NOTIFY passwordRequiredChanged)
    Q_PROPERTY(QString passwordFileName READ passwordFileName NOTIFY passwordRequiredChanged)
    Q_PROPERTY(QString passwordError READ passwordError NOTIFY passwordErrorChanged)
    Q_PROPERTY(QUrl defaultSaveUrl READ defaultSaveUrl NOTIFY documentChanged)
    Q_PROPERTY(int formsRevision READ formsRevision NOTIFY formsChanged)
    Q_PROPERTY(QString notice READ notice NOTIFY noticeChanged)

public:
    explicit Backend(PageProvider *pages, FilePicker *filePicker, QObject *parent = nullptr);
    ~Backend() override;

    bool hasDocument() const { return bool(m_document); }
    QString fileName() const;
    int pageCount() const { return int(m_pageSizes.size()); }
    int currentPage() const { return m_currentPage; }
    int generation() const { return m_generation; }
    bool dirty() const { return m_dirty; }
    bool canSave() const;
    int markupRevision() const { return m_markupRevision; }
    bool passwordRequired() const { return bool(m_pendingDocument); }
    QString passwordFileName() const;
    QString passwordError() const { return m_passwordError; }
    QUrl defaultSaveUrl() const;
    int formsRevision() const { return m_formsRevision; }
    QString notice() const { return m_notice; }

    Q_INVOKABLE qreal pageWidth(int index) const;
    Q_INVOKABLE qreal pageHeight(int index) const;
    Q_INVOKABLE QVariantList formFieldsForPage(int page) const;
    Q_INVOKABLE QVariant formFieldValue(int index) const;
    Q_INVOKABLE QVariantList textBoxesForPage(int page);
    Q_INVOKABLE QVariantList markupsForPage(int page) const;
    Q_INVOKABLE QString textInRects(int page, const QVariantList &rects);
    Q_INVOKABLE bool addMarkup(int page, const QVariantList &rects, const QString &kind,
                               const QColor &color);
    Q_INVOKABLE void copyText(const QString &text);
    Q_INVOKABLE void openPicker();
    Q_INVOKABLE void savePicker();
    Q_INVOKABLE bool unlockDocument(QString password);
    Q_INVOKABLE void cancelPasswordRequest();

public slots:
    bool openFile(const QUrl &url);
    void setCurrentPage(int page);
    bool search(const QString &text);
    void setFormText(int field, const QString &value);
    void setFormChoice(int field, int choice);
    void setFormChoiceText(int field, const QString &value);
    void setFormButton(int field, bool value);
    bool saveCopy(const QUrl &url);
    void clearNotice();

signals:
    void documentChanged();
    void currentPageChanged();
    void dirtyChanged();
    void passwordRequiredChanged();
    void passwordErrorChanged();
    void formsChanged();
    void markupsChanged();
    void noticeChanged();

private:
    struct FormEntry {
        int page = -1;
        std::unique_ptr<Poppler::FormField> field;
    };

    // A run of text on a page, kept in normalized page coordinates with the
    // origin at the top-left, the convention QML draws with.
    struct TextBoxEntry {
        QRectF rect;
        QString text;
    };

    // A markup annotation the app knows about: either loaded from the file or
    // added in this session. Quads use the same normalized top-left convention
    // as the text boxes; the conversion to Poppler's geometry lives in the
    // two helpers next to addMarkup.
    struct Markup {
        int page = -1;
        QString kind;
        QColor color;
        QList<QRectF> quads;
    };

    const std::vector<TextBoxEntry> &textBoxes(int page);
    QList<QRectF> markupQuadsForRects(int page, const QVariantList &rects);

    bool formField(int index, Poppler::FormField **field);
    void setNotice(const QString &notice);
    void markFormChanged(bool refreshFormValues = false);
    void resetDocument();
    bool useDocument(const QString &path, std::unique_ptr<Poppler::Document> document,
                     QByteArray renderPassword = {});
    void clearPasswordRequest();
    void setPasswordError(const QString &error);

    PageProvider *m_pageProvider = nullptr;
    FilePicker *m_filePicker = nullptr;
    std::unique_ptr<Poppler::Document> m_document;
    std::unique_ptr<Poppler::Document> m_pendingDocument;
    std::vector<std::unique_ptr<Poppler::Page>> m_pages;
    std::vector<FormEntry> m_forms;
    std::vector<QSizeF> m_pageSizes;
    std::vector<std::vector<TextBoxEntry>> m_textBoxes;
    std::vector<char> m_textBoxesLoaded;
    std::vector<Markup> m_markups;
    QString m_path;
    QString m_pendingPath;
    QString m_passwordError;
    QString m_notice;
    int m_currentPage = 0;
    int m_generation = 0;
    int m_formsRevision = 0;
    int m_markupRevision = 0;
    bool m_dirty = false;
};
