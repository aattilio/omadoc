// Omadoc test suite: the PDF backend against fixtures built in temp dirs,
// the theme and translator against temp files, and the i18n catalogs and
// resources against the sources.

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest>

#include "backend.h"
#include "filepicker.h"
#include "pageprovider.h"
#include "theme.h"
#include "translator.h"

#include <poppler-qt6.h>

namespace {

// A file picker that never opens a dialog; the tests emit its signals
// directly when they want to drive open/save.
class FakeFilePicker : public FilePicker {
    Q_OBJECT
public:
    using FilePicker::FilePicker;
    void openPdf() override {}
    void savePdf(const QUrl &) override {}
};

// A minimal one-page PDF whose page shows `text`, with a correct xref table.
// With `withForm`, the page carries one AcroForm text field named "name".
QByteArray buildPdf(const QByteArray &text, bool withForm = false) {
    const QByteArray stream = "BT /F1 24 Tf 72 720 Td (" + text + ") Tj ET";
    QList<QPair<int, QByteArray>> objects = {
        {1, withForm ? "<< /Type /Catalog /Pages 2 0 R /AcroForm 6 0 R >>"
                     : "<< /Type /Catalog /Pages 2 0 R >>"},
        {2, "<< /Type /Pages /Kids [3 0 R] /Count 1 >>"},
        {3, withForm ? "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Annots [7 0 R] "
                        "/Resources << /Font << /F1 4 0 R >> >> /Contents 5 0 R >>"
                     : "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] "
                       "/Resources << /Font << /F1 4 0 R >> >> /Contents 5 0 R >>"},
        {4, "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"},
        {5, "<< /Length " + QByteArray::number(stream.size()) + " >>\nstream\n" + stream + "\nendstream"},
    };
    if (withForm) {
        objects << QPair<int, QByteArray>{6, "<< /Fields [7 0 R] /DR << /Font << /Helv 4 0 R >> >> /DA (/Helv 0 Tf 0 g) >>"};
        objects << QPair<int, QByteArray>{7, "<< /Type /Annot /Subtype /Widget /FT /Tx /T (name) /V () "
                                             "/Rect [72 700 300 720] /P 3 0 R >>"};
    }
    QByteArray pdf = "%PDF-1.4\n";
    QList<int> offsets;
    for (const auto &object : objects) {
        offsets.append(pdf.size());
        pdf += QByteArray::number(object.first) + " 0 obj\n" + object.second + "\nendobj\n";
    }
    const int xrefPos = pdf.size();
    pdf += "xref\n0 " + QByteArray::number(objects.size() + 1) + "\n";
    pdf += "0000000000 65535 f \n";
    for (const int offset : offsets)
        pdf += QStringLiteral("%1 00000 n \n").arg(offset, 10, 10, QLatin1Char('0')).toUtf8();
    pdf += "trailer\n<< /Size " + QByteArray::number(objects.size() + 1) + " /Root 1 0 R >>\n";
    pdf += "startxref\n" + QByteArray::number(xrefPos) + "\n%%EOF\n";
    return pdf;
}

QString writeFile(QTemporaryDir &dir, const QString &name, const QByteArray &content) {
    const QString path = dir.filePath(name);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return {};
    file.write(content);
    return path;
}

QJsonObject loadCatalog(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}

QStringList placeholders(const QString &text) {
    static const QRegularExpression re(QStringLiteral("%[0-9]+"));
    QStringList found;
    auto it = re.globalMatch(text);
    while (it.hasNext())
        found << it.next().captured(0);
    found.removeDuplicates();
    found.sort();
    return found;
}

} // namespace

class OmadocTests : public QObject {
    Q_OBJECT

private slots:
    void backendOpenSearchNavigate();
    void backendMissingFile();
    void backendPasswordFlow();
    void backendSaveCopy();
    void backendTextSelectionAndMarkup();
    void themeReadsColorsToml();
    void translatorStatics();
    void translatorCatalog();
    void catalogParity();
    void resourcesCoverSources();
};

void OmadocTests::backendOpenSearchNavigate() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("doc.pdf"), buildPdf("Hello Omadoc"));
    QVERIFY(!path.isEmpty());

    auto *pages = new PageProvider;
    FakeFilePicker picker;
    Backend backend(pages, &picker);

    QVERIFY(backend.openFile(QUrl::fromLocalFile(path)));
    QVERIFY(backend.hasDocument());
    QCOMPARE(backend.pageCount(), 1);
    QCOMPARE(backend.fileName(), QStringLiteral("doc.pdf"));
    QCOMPARE(backend.currentPage(), 0);
    QVERIFY(backend.pageWidth(0) > 0);
    QVERIFY(backend.pageHeight(0) > 0);

    QVERIFY(backend.search(QStringLiteral("Hello")));
    QCOMPARE(backend.currentPage(), 0);
    QVERIFY(!backend.search(QStringLiteral("not in the document")));

    // Out-of-range pages clamp back into the document.
    backend.setCurrentPage(5);
    QCOMPARE(backend.currentPage(), 0);
    backend.setCurrentPage(-3);
    QCOMPARE(backend.currentPage(), 0);

    delete pages;
}

void OmadocTests::backendMissingFile() {
    auto *pages = new PageProvider;
    FakeFilePicker picker;
    Backend backend(pages, &picker);

    QVERIFY(!backend.openFile(QUrl::fromLocalFile(QStringLiteral("/nonexistent/nope.pdf"))));
    QVERIFY(!backend.hasDocument());
    QVERIFY(!backend.notice().isEmpty());

    delete pages;
}

void OmadocTests::backendPasswordFlow() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString plain = writeFile(dir, QStringLiteral("plain.pdf"), buildPdf("Secret hello"));
    QVERIFY(!plain.isEmpty());
    const QString locked = dir.filePath(QStringLiteral("locked.pdf"));

    // qpdf AES-256-encrypts the fixture with a user password.
    QProcess qpdf;
    qpdf.start(QStringLiteral("qpdf"),
               {QStringLiteral("--encrypt"), QStringLiteral("secret"), QStringLiteral("owner"), QStringLiteral("256"),
                QStringLiteral("--"), plain, locked});
    QVERIFY2(qpdf.waitForFinished(15000), "qpdf is required to build the encrypted fixture");
    QCOMPARE(qpdf.exitCode(), 0);

    auto *pages = new PageProvider;
    FakeFilePicker picker;
    Backend backend(pages, &picker);

    // A locked PDF opens as a password request, not a document.
    QVERIFY(!backend.openFile(QUrl::fromLocalFile(locked)));
    QVERIFY(!backend.hasDocument());
    QVERIFY(backend.passwordRequired());
    QCOMPARE(backend.passwordFileName(), QStringLiteral("locked.pdf"));

    // A wrong password refuses and keeps asking.
    QVERIFY(!backend.unlockDocument(QStringLiteral("wrong")));
    QVERIFY(backend.passwordRequired());
    QVERIFY(!backend.passwordError().isEmpty());

    // The right password unlocks and renders.
    QVERIFY(backend.unlockDocument(QStringLiteral("secret")));
    QVERIFY(backend.hasDocument());
    QVERIFY(!backend.passwordRequired());
    QCOMPARE(backend.pageCount(), 1);
    QVERIFY(backend.search(QStringLiteral("Secret")));

    // Cancelling a fresh request on the same document keeps the open one.
    QVERIFY(!backend.openFile(QUrl::fromLocalFile(locked)));
    QVERIFY(backend.passwordRequired());
    backend.cancelPasswordRequest();
    QVERIFY(!backend.passwordRequired());
    QVERIFY(backend.hasDocument());
    QCOMPARE(backend.fileName(), QStringLiteral("locked.pdf"));
    QVERIFY(backend.passwordError().isEmpty());

    delete pages;
}

void OmadocTests::backendSaveCopy() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("orig.pdf"), buildPdf("Copy me", true));
    QVERIFY(!path.isEmpty());

    auto *pages = new PageProvider;
    FakeFilePicker picker;
    Backend backend(pages, &picker);
    QVERIFY(backend.openFile(QUrl::fromLocalFile(path)));

    // The AcroForm text field is listed, empty at first.
    const QVariantList fields = backend.formFieldsForPage(0);
    QCOMPARE(fields.size(), 1);
    QVERIFY(!backend.dirty());
    QVERIFY(!backend.canSave());

    // Filling it dirties the document and makes a save-as possible.
    backend.setFormText(0, QStringLiteral("Ada"));
    QVERIFY(backend.dirty());
    QVERIFY(backend.canSave());
    QCOMPARE(backend.formFieldValue(0).toString(), QStringLiteral("Ada"));

    const QUrl target = QUrl::fromLocalFile(dir.filePath(QStringLiteral("copy.pdf")));
    QVERIFY(backend.saveCopy(target));
    QFile saved(target.toLocalFile());
    QVERIFY(saved.open(QIODevice::ReadOnly));
    const QByteArray bytes = saved.readAll();
    QVERIFY(bytes.startsWith("%PDF"));
    QVERIFY(bytes.contains("Ada"));
    QVERIFY(!backend.dirty());

    // Saving over the original path is refused, so originals stay untouched.
    QVERIFY(!backend.saveCopy(QUrl::fromLocalFile(path)));

    delete pages;
}

void OmadocTests::backendTextSelectionAndMarkup() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFile(dir, QStringLiteral("doc.pdf"), buildPdf("Hello Omadoc"));
    QVERIFY(!path.isEmpty());

    auto *pages = new PageProvider;
    FakeFilePicker picker;
    Backend backend(pages, &picker);
    QVERIFY(backend.openFile(QUrl::fromLocalFile(path)));

    // Text boxes come back top-down: the fixture line sits at PDF y=720 of a
    // 792-point page, so a top-left origin puts it in the top fifth. A
    // bottom-left origin would land it above 80%.
    const QVariantList boxes = backend.textBoxesForPage(0);
    QVERIFY(boxes.size() >= 2);
    qreal firstTop = 1.0;
    qreal lastBottom = 0.0;
    QRectF firstBox;
    QRectF secondBox;
    for (const auto &value : boxes) {
        const QVariantMap box = value.toMap();
        const QRectF rect(box.value("x").toReal(), box.value("y").toReal(),
                          box.value("width").toReal(), box.value("height").toReal());
        if (!firstBox.isValid())
            firstBox = rect;
        else if (!secondBox.isValid())
            secondBox = rect;
        firstTop = qMin(firstTop, rect.top());
        lastBottom = qMax(lastBottom, rect.bottom());
    }
    QVERIFY(firstBox.isValid());
    QVERIFY(secondBox.isValid());
    QVERIFY(firstTop < 0.2);

    // A drag over the whole line copies the words in reading order, joined
    // with spaces, and an empty selection copies nothing.
    const QVariantList line{QVariant(QRectF(0.0, firstTop - 0.01, 1.0, lastBottom - firstTop + 0.02))};
    QCOMPARE(backend.textInRects(0, line), QStringLiteral("Hello Omadoc"));
    QVERIFY(backend.textInRects(0, {}).isEmpty());

    // A markup covers the selected words, dirties the document, and a save
    // becomes possible without any form field in the file.
    QVERIFY(!backend.dirty());
    QVERIFY(!backend.canSave());
    QVERIFY(backend.addMarkup(0, line, QStringLiteral("highlight"), QColor(0xFF, 0x00, 0x00)));
    QVERIFY(backend.dirty());
    QVERIFY(backend.canSave());
    const QVariantList markups = backend.markupsForPage(0);
    QCOMPARE(markups.size(), 1);
    const QVariantMap markup = markups.constFirst().toMap();
    QCOMPARE(markup.value("kind").toString(), QStringLiteral("highlight"));
    QVERIFY(!markup.value("quads").toList().isEmpty());

    // Unknown kinds and empty page areas mark up nothing.
    QVERIFY(!backend.addMarkup(0, line, QStringLiteral("circled"), QColor(Qt::red)));
    QVERIFY(!backend.addMarkup(0, QVariantList{QVariant(QRectF(0.4, 0.6, 0.1, 0.05))},
                               QStringLiteral("highlight"), QColor(Qt::yellow)));

    // The saved copy carries the annotation. Reopened through the backend,
    // the markup is listed again with the same geometry.
    const QUrl target = QUrl::fromLocalFile(dir.filePath(QStringLiteral("marked.pdf")));
    QVERIFY(backend.saveCopy(target));

    Backend reopened(pages, &picker);
    QVERIFY(reopened.openFile(target));
    const QVariantList loaded = reopened.markupsForPage(0);
    QCOMPARE(loaded.size(), 1);
    QCOMPARE(loaded.constFirst().toMap().value("kind").toString(), QStringLiteral("highlight"));
    const QVariantList loadedQuads = loaded.constFirst().toMap().value("quads").toList();
    QVERIFY(!loadedQuads.isEmpty());

    // Rendering the saved page tints the background gap between the two
    // marked words, and leaves the vertically mirrored point untouched. This
    // is what pins Poppler's annotation geometry to the app's top-left
    // convention: with the conversion flipped, the tint appears at the
    // mirrored point instead and both checks fail.
    std::unique_ptr<Poppler::Document> saved(Poppler::Document::load(target.toLocalFile()));
    QVERIFY(saved);
    const std::unique_ptr<Poppler::Page> savedPage(saved->page(0));
    QVERIFY(savedPage);
    const QImage image = savedPage->renderToImage(150.0, 150.0);
    QVERIFY(!image.isNull());

    // The middle of the whitespace between the two words: background the
    // highlight covers, never a glyph of its own.
    const QPointF gap((firstBox.right() + secondBox.left()) / 2.0, firstBox.center().y());
    const QPointF tintedPoint(gap.x() * image.width(), gap.y() * image.height());
    const QPointF mirrored(tintedPoint.x(), image.height() - tintedPoint.y());
    const QColor tinted = image.pixelColor(tintedPoint.toPoint());
    const QColor plain = image.pixelColor(mirrored.toPoint());
    QVERIFY(tinted.value() < 240 || tinted.saturation() > 10);
    QVERIFY(plain.value() > 240 && plain.saturation() < 10);

    delete pages;
}

void OmadocTests::themeReadsColorsToml() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(QDir().mkpath(dir.path() + QStringLiteral("/theme")));
    writeFile(dir, QStringLiteral("theme/colors.toml"),
              "mode = \"light\"\n"
              "accent = \"#FFD60A\"\n"
              "background = \"#FFFFFF\" # trailing comments parse too\n"
              "foreground = \"#101010\"\n");

    Theme theme(dir.path());
    QCOMPARE(theme.accent(), QColor("#FFD60A"));
    QCOMPARE(theme.background(), QColor("#FFFFFF"));
    QCOMPARE(theme.foreground(), QColor("#101010"));
    QVERIFY(theme.light());

    // Without a mode line the theme reads as dark.
    QTemporaryDir dark;
    QVERIFY(dark.isValid());
    QVERIFY(QDir().mkpath(dark.path() + QStringLiteral("/theme")));
    writeFile(dark, QStringLiteral("theme/colors.toml"), "accent = \"#8AB4F8\"\n");
    Theme darkTheme(dark.path());
    QVERIFY(!darkTheme.light());
    QCOMPARE(darkTheme.accent(), QColor("#8AB4F8"));
}

void OmadocTests::translatorStatics() {
    QCOMPARE(Translator::pluralCategory(QStringLiteral("en"), 1), QStringLiteral("one"));
    QCOMPARE(Translator::pluralCategory(QStringLiteral("en"), 2), QStringLiteral("other"));
    QCOMPARE(Translator::pluralCategory(QStringLiteral("it"), 1), QStringLiteral("one"));
    QCOMPARE(Translator::pluralCategory(QStringLiteral("ar"), 0), QStringLiteral("zero"));
    QCOMPARE(Translator::pluralCategory(QStringLiteral("ar"), 2), QStringLiteral("two"));
    QCOMPARE(Translator::pluralCategory(QStringLiteral("ar"), 5), QStringLiteral("few"));
    QCOMPARE(Translator::pluralCategory(QStringLiteral("ar"), 11), QStringLiteral("many"));

    // catalog() falls back from a regional code toward English one step at
    // a time and records which catalog each string came from.
    const QString i18n = QStringLiteral(OMADOC_SOURCE_DIR) + QStringLiteral("/src/i18n");
    const auto italian = Translator::catalog(i18n, QStringLiteral("it"));
    QVERIFY(!italian.isEmpty());
    QCOMPARE(italian.constBegin().value().first, QStringLiteral("it"));
    const auto english = Translator::catalog(i18n, QStringLiteral("en"));
    QCOMPARE(english.constBegin().value().first, QStringLiteral("en"));
    // An unknown language gets English strings tagged as English.
    const auto unknown = Translator::catalog(i18n, QStringLiteral("xx"));
    QCOMPARE(unknown.constBegin().value().first, QStringLiteral("en"));
}

void OmadocTests::translatorCatalog() {
    const QString i18n = QStringLiteral(OMADOC_SOURCE_DIR) + QStringLiteral("/src/i18n");
    const QJsonObject italian = loadCatalog(i18n + QStringLiteral("/it.json"));
    QVERIFY(!italian.isEmpty());
    const QString source = italian.constBegin().key();

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString langFile = writeFile(dir, QStringLiteral("language"), "it\n");
    Translator translator(langFile, i18n);
    QCOMPARE(translator.language(), QStringLiteral("it"));
    QCOMPARE(translator.translate("Backend", source.toUtf8().constData()), italian.value(source).toString());

    // English has no translation loaded, so the source text comes back.
    const QString enFile = writeFile(dir, QStringLiteral("en-language"), "en\n");
    Translator english(enFile, i18n);
    QCOMPARE(english.translate("Backend", source.toUtf8().constData()), source);
}

void OmadocTests::catalogParity() {
    const QString i18n = QStringLiteral(OMADOC_SOURCE_DIR) + QStringLiteral("/src/i18n");
    const QJsonObject english = loadCatalog(i18n + QStringLiteral("/en.json"));
    QVERIFY(!english.isEmpty());

    const QDir dir(i18n);
    const QStringList catalogs = dir.entryList({QStringLiteral("*.json")}, QDir::Files);
    QVERIFY(catalogs.size() >= 2);
    for (const QString &name : catalogs) {
        if (name == QStringLiteral("en.json"))
            continue;
        const QJsonObject catalog = loadCatalog(dir.filePath(name));
        QVERIFY2(!catalog.isEmpty(), qPrintable(name + " is not valid JSON"));
        // Every catalog translates exactly what en.json lists.
        QCOMPARE(catalog.keys(), english.keys());
        for (auto it = english.constBegin(); it != english.constEnd(); ++it) {
            const QJsonValue translated = catalog.value(it.key());
            if (it.value().isObject()) {
                // A counted string keeps its plural forms, "other" included.
                QVERIFY2(translated.isObject(), qPrintable(name + ": " + it.key()));
                QVERIFY2(translated.toObject().contains(QStringLiteral("other")),
                         qPrintable(name + ": " + it.key() + " lacks an other form"));
            } else {
                QVERIFY2(translated.isString(), qPrintable(name + ": " + it.key()));
                QCOMPARE(placeholders(translated.toString()), placeholders(it.value().toString()));
            }
        }
    }
}

void OmadocTests::resourcesCoverSources() {
    const QString root = QStringLiteral(OMADOC_SOURCE_DIR);
    QFile qrc(root + QStringLiteral("/src/resources.qrc"));
    QVERIFY(qrc.open(QIODevice::ReadOnly));
    const QString listed = QString::fromUtf8(qrc.readAll());

    const QDir src(root + QStringLiteral("/src"));
    QStringList missing;
    for (const QString &name : src.entryList({QStringLiteral("*.qml")}, QDir::Files))
        if (!listed.contains(name))
            missing << name;
    for (const QString &name : src.entryList({QStringLiteral("*.qrc")}, QDir::Files, QDir::Name))
        if (name != QStringLiteral("resources.qrc") && !listed.contains(name))
            missing << name;
    const QDir i18n(root + QStringLiteral("/src/i18n"));
    for (const QString &name : i18n.entryList({QStringLiteral("*.json")}, QDir::Files))
        if (!listed.contains(name))
            missing << QStringLiteral("i18n/") + name;
    QVERIFY2(missing.isEmpty(), qPrintable("not in resources.qrc: " + missing.join(QStringLiteral(", "))));
}

QTEST_MAIN(OmadocTests)
#include "omadoc_tests.moc"
