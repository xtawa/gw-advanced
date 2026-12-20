/*
 * The ambient pictures of watch faces, with the launcher's real ambientpicture.cpp and
 * ambientoffload.cpp and a library that remembers what it was asked.
 */
#include <QBuffer>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>

#include <MDConfItem>
#include <dlfcn.h>
#include <sys/stat.h>
#include <unistd.h>

#include "ambientchange.h"
#include "ambientoffload.h"
#include "ambientpicture.h"

extern "C" {
#include "aod_offload.h"
}

struct fake {
    int init, arm, arm_picture, check, running;
    int inits, arms, pictures, checks, fails, disarms;
    int hour12;
    struct aod_picture picture;
    struct aod_clock clocks[2];
    unsigned background, cells[2];
};

static QByteArray png(const QImage &image)
{
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return bytes;
}

static QImage filled(int w, int h, QRgb color)
{
    QImage image(w, h, QImage::Format_ARGB32);
    image.fill(color);
    return image;
}

static QByteArray chunk(const char *type, const QByteArray &data)
{
    QByteArray out(4, 0);
    qToBigEndian<quint32>(data.size(), out.data());
    const QByteArray body = QByteArray(type, 4) + data;
    // as zlib does it
    quint32 crc = 0xffffffff;
    for (const char c : body) {
        crc ^= uchar(c);
        for (int i = 0; i < 8; i++) {
            crc = crc >> 1 ^ (crc & 1 ? 0xedb88320 : 0);
        }
    }
    QByteArray end(4, 0);
    qToBigEndian<quint32>(~crc, end.data());
    return out + body + end;
}

typedef std::function<void(QJsonObject &)> Change;
Q_DECLARE_METATYPE(Change)

class Ambient : public QObject
{
    Q_OBJECT

    QTemporaryDir *m_dir = nullptr;
    QString m_face;
    struct fake *m_fake = nullptr;

    QString path(const QString &name) { return m_dir->filePath("face/" + name); }
    void put(const QString &file, const QByteArray &content)
    {
        QFile f(file);
        QVERIFY2(f.open(QIODevice::WriteOnly | QIODevice::Truncate), qPrintable(file));
        f.write(content);
    }
    static QJsonObject clock(int x = 77)
    {
        return { { "hours", "24" }, { "leadingZero", true }, { "cells", "a/digits.png" }, { "cell", QJsonArray { 68, 96 } },
                 { "h10", QJsonArray { x, 177 } }, { "h1", QJsonArray { 145, 177 } },
                 { "m10", QJsonArray { 237, 177 } }, { "m1", QJsonArray { 305, 177 } } };
    }
    static QJsonObject root()
    {
        QJsonObject twelve = clock(54);
        twelve["hours"] = "12";
        twelve["leadingZero"] = false;
        twelve.remove("h1");
        return { { "version", 1 }, { "size", QJsonArray { 450, 450 } }, { "shift", 10 },
                 { "defaults", QJsonObject { { "hour_format", "24h" } } },
                 { "pictures", QJsonArray {
                       QJsonObject { { "when", QJsonObject { { "option:hour_format", "24h" } } },
                                     { "background", "a/24h.png" }, { "clocks", QJsonArray { clock() } } },
                       QJsonObject { { "when", QJsonObject { { "option:hour_format", "12h" } } },
                                     { "clocks", QJsonArray { twelve, clock(90) } } } } } };
    }
    void write(const QJsonObject &o) { put(path("ambient.json"), QJsonDocument(o).toJson()); }
    // The first picture, changed
    static QJsonObject changed(const std::function<void(QJsonObject &)> &change)
    {
        QJsonObject o = root();
        QJsonArray pictures = o["pictures"].toArray();
        QJsonObject first = pictures[0].toObject();
        change(first);
        pictures[0] = first;
        o["pictures"] = pictures;
        return o;
    }
    static QJsonObject changedClock(const std::function<void(QJsonObject &)> &change)
    {
        return changed([&](QJsonObject &p) {
            QJsonObject c = clock();
            change(c);
            p["clocks"] = QJsonArray { c };
        });
    }
    AmbientOffload *offload()
    {
        qputenv("AOD_OFFLOAD", "1");
        AmbientOffload *o = AmbientOffload::create(this);
        if (!m_fake) {
            void *library = dlopen("libaodoffload.so.0", RTLD_NOW);
            m_fake = library ? reinterpret_cast<struct fake *(*)()>(dlsym(library, "fake_offload"))() : nullptr;
        }
        return o;
    }

private slots:
    void init()
    {
        m_dir = new QTemporaryDir;
        m_face = m_dir->filePath("face.qml");
        QVERIFY(QDir(m_dir->path()).mkpath("face/a"));
        write(root());
        QImage digits = filled(680, 96, 0);
        for (int i = 0; i < 10; i++) {
            digits.setPixelColor(i * 68 + 5, 7, QColor(10 * i, 20, 30, 200));
        }
        put(path("a/digits.png"), png(digits));
        put(path("a/24h.png"), png(filled(450, 450, qRgb(1, 2, 3))));
        MDConfItem::values.clear();
        QLocale::setDefault(QLocale("pl_PL"));
        if (m_fake) {
            *m_fake = {};
        }
    }
    void cleanup()
    {
        delete m_dir;
        m_dir = nullptr;
    }

    void absent_data()
    {
        QTest::addColumn<QString>("face");
        QTest::newRow("empty") << "";
        QTest::newRow("no such face") << "/nowhere/face.qml";
        QTest::newRow("relative") << "face.qml";
        QTest::newRow("no file") << "http://example.org/face.qml";
        QTest::newRow("qrc") << "qrc:/face.qml";
        QTest::newRow("no QML") << "/usr/face.txt";
        QTest::newRow("odd name") << "/usr/a b.qml";
        QTest::newRow("dots") << "/usr/...qml";
        QTest::newRow("long") << "/usr/" + QString(200, 'a') + ".qml";
        QTest::newRow("very long") << "file:///" + QString(100000, 'a') + ".qml";
        QTest::newRow("null") << QString("/usr/a") + QChar(0) + "b.qml";
        QTest::newRow("undefined") << "undefined";
    }
    void absent()
    {
        QFETCH(QString, face);
        const AmbientPicture p = AmbientPicture::read(face);
        QCOMPARE(p.state(), AmbientPicture::Absent);
        QVERIFY(!p.changed() && p.keys().isEmpty() && p.choose({}, "pl_PL", false) == -1);
        AmbientPicture::Decoded d;
        QString error;
        QVERIFY(!p.decode(0, QSize(450, 450), &d, &error));
    }

    // Where a file is, but not the name of a face
    void odd_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("suffix");
        QTest::newRow("space") << "a b" << ".qml";
        QTest::newRow("dot first") << ".a" << ".qml";
        QTest::newRow("slash as it were") << "a%2f" << ".qml";
        QTest::newRow("quote") << "a'" << ".qml";
        QTest::newRow("long") << QString(129, 'a') << ".qml";
        QTest::newRow("no QML") << "a" << ".txt";
        QTest::newRow("no suffix") << "a" << "";
    }
    void odd()
    {
        QFETCH(QString, name);
        QFETCH(QString, suffix);
        QVERIFY(QDir(m_dir->path()).mkdir(name));
        put(m_dir->filePath(name + "/ambient.json"), QJsonDocument(root()).toJson());
        QCOMPARE(AmbientPicture::read(m_dir->filePath(name + suffix)).state(), AmbientPicture::Absent);
        // the longest that may be
        const QString longest(128, 'a');
        QVERIFY(QDir(m_dir->path()).mkdir(longest));
        put(m_dir->filePath(longest + "/ambient.json"), QJsonDocument(root()).toJson());
        QCOMPARE(AmbientPicture::read(m_dir->filePath(longest + ".qml")).state(), AmbientPicture::Read);
    }
    void relative()
    {
        const QString before = QDir::currentPath();
        QVERIFY(QDir::setCurrent(m_dir->path()));
        const AmbientPicture p = AmbientPicture::read("face.qml");
        QVERIFY(QDir::setCurrent(before));
        QCOMPARE(p.state(), AmbientPicture::Absent);
        // cut at the null, it would be another directory, which has the file
        QCOMPARE(AmbientPicture::read(path("") + QChar(0) + "/face.qml").state(), AmbientPicture::Absent);
    }

    void whole()
    {
        for (const QString &face : { m_face, QUrl::fromLocalFile(m_face).toString() }) {
            const AmbientPicture p = AmbientPicture::read(face);
            QVERIFY2(p.state() == AmbientPicture::Read, qPrintable(p.error()));
            QCOMPARE(p.keys(), QStringList { "/org/asteroidos/watchfaces/face/hour_format" });
        }
        AmbientPicture::Decoded d;
        QString error;
        const AmbientPicture p = AmbientPicture::read(m_face);
        QVERIFY(p.decode(0, QSize(450, 450), &d, &error));
        QCOMPARE(d.background.format(), QImage::Format_ARGB32);
        QCOMPARE(d.background.pixel(449, 449), qRgb(1, 2, 3));
        QCOMPARE(d.shift, 10);
        QCOMPARE(d.clocks.size(), 1);
        QCOMPARE(d.clocks[0].at[AmbientPicture::M1], QPoint(305, 177));
        QCOMPARE(d.clocks[0].cells.pixel(3 * 68 + 5, 7), qRgba(30, 20, 30, 200));
        QVERIFY(p.decode(1, QSize(450, 450), &d, &error));
        QCOMPARE(d.background.pixel(3, 3), qRgb(0, 0, 0));
        QCOMPARE(d.clocks.size(), 2);
        QVERIFY(d.clocks[0].shown[AmbientPicture::H10] && !d.clocks[0].shown[AmbientPicture::H1] && !d.clocks[0].leadingZero);
        QCOMPARE(d.clocks[0].hours, AmbientPicture::Twelve);
        QVERIFY(!p.decode(2, QSize(450, 450), &d, &error) && !p.decode(-1, QSize(450, 450), &d, &error));
    }

    void absentVersion()
    {
        QJsonObject o = root();
        for (const double version : { 0., 2., 1.5, 1e300 }) {
            o["version"] = version;
            o["new"] = true;
            write(o);
            QCOMPARE(AmbientPicture::read(m_face).state(), AmbientPicture::Absent);
        }
    }

    void broken_data()
    {
        QTest::addColumn<QByteArray>("json");
        const auto add = [](const char *name, const QJsonObject &o) { QTest::newRow(name) << QJsonDocument(o).toJson(); };
        const auto top = [&](const char *name, const QString &key, const QJsonValue &value) {
            QJsonObject o = root();
            o[key] = value;
            add(name, o);
        };
        QTest::newRow("empty") << QByteArray();
        QTest::newRow("no JSON") << QByteArray("{");
        QTest::newRow("array") << QByteArray("[]");
        QTest::newRow("deep") << QByteArray(30000, '[') + QByteArray(30000, ']');
        QTest::newRow("deep inside") << QByteArray("{\"version\":1,\"x\":") + QByteArray(2000, '[') + QByteArray(2000, ']') + "}";
        QTest::newRow("binary") << QByteArray("\0\xff\xfe{}", 5);
        QTest::newRow("too large") << QJsonDocument(root()).toJson() + QByteArray(64 * 1024, ' ');
        top("no version", "version", QJsonValue());
        top("text as version", "version", "1");
        top("unknown", "hands", true);
        top("size", "size", QJsonArray { 450 });
        top("size of three", "size", QJsonArray { 450, 450, 450 });
        top("small", "size", QJsonArray { 199, 450 });
        top("large", "size", QJsonArray { 450, 1025 });
        top("fraction", "size", QJsonArray { 450.5, 450 });
        top("size of text", "size", QJsonArray { "450", "450" });
        top("shift", "shift", 11);
        top("negative shift", "shift", -1);
        top("huge shift", "shift", 1e300);
        top("shift of text", "shift", "1");
        top("null shift", "shift", QJsonValue::Null);
        top("defaults", "defaults", "a");
        top("default of number", "defaults", QJsonObject { { "a", 1 } });
        top("default of odd name", "defaults", QJsonObject { { "../a", "b" } });
        top("long default", "defaults", QJsonObject { { "a", QString(257, 'a') } });
        QJsonObject nine;
        for (int i = 0; i < 9; i++) {
            nine[QString("o%1").arg(i)] = "x";
        }
        top("nine defaults", "defaults", nine);
        top("no pictures", "pictures", QJsonArray());
        top("pictures", "pictures", QJsonObject());
        top("picture", "pictures", QJsonArray { 1 });
        QJsonArray many;
        for (int i = 0; i < 33; i++) {
            many += root()["pictures"].toArray()[1];
        }
        top("33 pictures", "pictures", many);
        const auto picture = [&](const char *name, const QString &key, const QJsonValue &value) {
            add(name, changed([&](QJsonObject &p) { p[key] = value; }));
        };
        picture("unknown in picture", "hands", 1);
        picture("when", "when", 1);
        picture("unknown when", "when", QJsonObject { { "battery", "1" } });
        picture("when, odd option", "when", QJsonObject { { "option:", "1" } });
        picture("when, up", "when", QJsonObject { { "option:../x", "1" } });
        picture("when, absolute", "when", QJsonObject { { "option:/x", "1" } });
        picture("when, slash at the end", "when", QJsonObject { { "option:x/", "1" } });
        picture("when, two slashes", "when", QJsonObject { { "option:x//y", "1" } });
        picture("when, newline", "when", QJsonObject { { "option:x\n", "1" } });
        picture("when, deep", "when", QJsonObject { { "option:a/b/c/d", "1" } });
        picture("when, number", "when", QJsonObject { { "option:x", 1 } });
        picture("when, nothing", "when", QJsonObject { { "option:x", QJsonArray() } });
        picture("when, array of numbers", "when", QJsonObject { { "option:x", QJsonArray { 1 } } });
        picture("when, nine keys", "when", [&] {
            QJsonObject when { { "language", "pl" }, { "hours", "24" } };
            for (int i = 0; i < 7; i++) {
                when[QString("option:o%1").arg(i)] = "x";
            }
            return when;
        }());
        picture("when, hours", "when", QJsonObject { { "hours", "13" } });
        picture("when, nine", "when", [&] {
            QJsonObject when;
            for (const QString &key : nine.keys()) {
                when["option:" + key] = "x";
            }
            return when;
        }());
        picture("when, many values", "when", QJsonObject { { "option:x", [] {
            QJsonArray values;
            for (int i = 0; i < 33; i++) {
                values += "x";
            }
            return values;
        }() } });
        QJsonArray options;
        for (int i = 0; i < 9; i++) {
            options += QJsonObject { { "when", QJsonObject { { QString("option:o%1").arg(i), "x" } } }, { "clocks", QJsonArray { clock() } } };
        }
        top("nine options", "pictures", options);
        picture("background", "background", 1);
        picture("color", "background", "#12345");
        picture("color, long", "background", "#1234567");
        picture("absolute file", "background", "/etc/a.png");
        picture("file above", "background", "../a.png");
        picture("file above, inside", "background", "a/../../a.png");
        picture("file of dots", "background", "a/./b.png");
        picture("hidden file", "background", ".a.png");
        picture("no PNG", "background", "a.jpg");
        picture("rendered", "background", "rendered");
        picture("null in the file", "background", QString("a") + QChar(0) + ".png");
        picture("newline in the file", "background", "a.png\n");
        picture("deep file", "background", "a/b/c/d/e/f.png");
        picture("no clocks", "clocks", QJsonArray());
        picture("three clocks", "clocks", QJsonArray { clock(), clock(), clock() });
        picture("clock", "clocks", QJsonArray { 1 });
        const auto one = [&](const char *name, const QString &key, const QJsonValue &value) {
            add(name, changedClock([&](QJsonObject &c) {
                if (value.isUndefined()) {
                    c.remove(key);
                } else {
                    c[key] = value;
                }
            }));
        };
        for (const char *key : { "hours", "leadingZero", "cells", "cell" }) {
            QTest::newRow((QByteArray("without ") + key).constData())
                << QJsonDocument(changedClock([&](QJsonObject &c) { c.remove(QLatin1StringView(key)); })).toJson();
        }
        one("unknown in clock", "color", "#ffffff");
        one("hours", "hours", "13");
        one("hours as number", "hours", 24);
        one("leadingZero", "leadingZero", 1);
        one("cells", "cells", "../digits.png");
        one("small cell", "cell", QJsonArray { 7, 96 });
        one("large cell", "cell", QJsonArray { 68, 201 });
        one("left", "h10", QJsonArray { 9, 177 });
        one("top", "h10", QJsonArray { 77, 9 });
        one("right", "m1", QJsonArray { 373, 177 });
        one("bottom", "m1", QJsonArray { 305, 345 });
        one("negative", "h10", QJsonArray { -1, 177 });
        one("far", "h10", QJsonArray { 2147483647, 177 });
        one("further", "h10", QJsonArray { 1e18, 177 });
        one("one number", "h10", 1);
        add("no digits", changedClock([](QJsonObject &c) {
            for (const char *d : { "h10", "h1", "m10", "m1" }) {
                c.remove(QLatin1StringView(d));
            }
        }));
    }
    void broken()
    {
        QFETCH(QByteArray, json);
        put(path("ambient.json"), json);
        const AmbientPicture p = AmbientPicture::read(m_face);
        QCOMPARE(p.state(), AmbientPicture::Broken);
        QVERIFY(!p.error().isEmpty() && p.error().size() < 400 && p.choose({}, "pl_PL", false) == -1);
        AmbientPicture::Decoded d;
        QString error;
        QVERIFY(!p.decode(0, QSize(450, 450), &d, &error) && d.background.isNull());
    }

    void limits()
    {
        write(changedClock([](QJsonObject &c) {
            c["h10"] = QJsonArray { 10, 10 };
            c["m1"] = QJsonArray { 372, 344 };
            c["cells"] = "a/b/c/d/digits.png";
        }));
        QCOMPARE(AmbientPicture::read(m_face).state(), AmbientPicture::Read);
        QJsonObject o = root();
        o["shift"] = 0;
        QJsonArray pictures;
        for (int i = 0; i < 32; i++) {
            pictures += QJsonObject { { "when", QJsonObject { { QString("option:a/b/o%1").arg(i % 8), QString(256, 'x') } } },
                                      { "clocks", QJsonArray { clock() } } };
        }
        o["pictures"] = pictures;
        write(o);
        const AmbientPicture p = AmbientPicture::read(m_face);
        QVERIFY2(p.state() == AmbientPicture::Read, qPrintable(p.error()));
        QCOMPARE(p.keys().size(), 8);
    }

    void links()
    {
        const auto state = [this] { return AmbientPicture::read(m_face).state(); };
        const auto decodes = [this](QString *error) {
            AmbientPicture::Decoded d;
            return AmbientPicture::read(m_face).decode(0, QSize(450, 450), &d, error);
        };
        QString error;
        QVERIFY(decodes(&error));
        // a picture that is a link, and a directory on the way
        QVERIFY(QFile::rename(path("a/24h.png"), path("real.png")) && QFile::link(path("real.png"), path("a/24h.png")));
        QVERIFY(!decodes(&error) && !error.isEmpty());
        QVERIFY(QFile::remove(path("a/24h.png")) && QFile::rename(path("real.png"), path("a/24h.png")));
        error.clear();
        QVERIFY(decodes(&error));
        QVERIFY(QFile::rename(path("a"), path("b")) && QFile::link(path("b"), path("a")));
        QVERIFY(!decodes(&error));
        QVERIFY(QFile::remove(path("a")) && QFile::rename(path("b"), path("a")));
        // a pipe, for which a read would wait
        QVERIFY(QFile::rename(path("a/24h.png"), path("real.png")));
        QCOMPARE(mkfifo(QFile::encodeName(path("a/24h.png")).constData(), 0600), 0);
        QElapsedTimer timer;
        timer.start();
        QVERIFY(!decodes(&error) && timer.elapsed() < 1000);
        QCOMPARE(error, QString("no regular file"));
        QVERIFY(QFile::remove(path("a/24h.png")));
        QVERIFY(!decodes(&error));
        QCOMPARE(error, QString("missing"));
        // the same for the file itself
        QVERIFY(QFile::rename(path("ambient.json"), path("real.json")));
        QCOMPARE(state(), AmbientPicture::Absent);
        QVERIFY(QFile::link(path("real.json"), path("ambient.json")));
        QCOMPARE(state(), AmbientPicture::Broken);
        QVERIFY(QFile::remove(path("ambient.json")));
        QCOMPARE(mkfifo(QFile::encodeName(path("ambient.json")).constData(), 0600), 0);
        QCOMPARE(state(), AmbientPicture::Broken);
        QVERIFY(QFile::remove(path("ambient.json")) && QDir().mkdir(path("ambient.json")));
        QCOMPARE(state(), AmbientPicture::Broken);
        // the directory of the face
        QVERIFY(QDir().rmdir(path("ambient.json")) && QFile::rename(path("real.json"), path("ambient.json")));
        QCOMPARE(state(), AmbientPicture::Read);
        QVERIFY(QFile::rename(m_dir->filePath("face"), m_dir->filePath("other")));
        QVERIFY(QFile::link(m_dir->filePath("other"), m_dir->filePath("face")));
        QCOMPARE(state(), AmbientPicture::Absent);
        QVERIFY(QFile::remove(m_dir->filePath("face")));
        put(m_dir->filePath("face"), "x");
        QCOMPARE(state(), AmbientPicture::Absent);
    }

    void changes()
    {
        AmbientPicture p = AmbientPicture::read(m_face);
        QVERIFY(!p.changed());
        write(changedClock([](QJsonObject &c) { c["hours"] = "system"; }));
        QVERIFY(p.changed());
        p = AmbientPicture::read(m_face);
        QVERIFY(!p.changed() && QFile::remove(path("ambient.json")) && p.changed());
        p = AmbientPicture::read(m_face);
        QCOMPARE(p.state(), AmbientPicture::Absent);
        QVERIFY(!p.changed());
        write(root());
        QVERIFY(p.changed());
    }

    void choice()
    {
        QJsonObject o = root();
        const auto with = [](const QJsonObject &when) {
            return QJsonObject { { "when", when }, { "clocks", QJsonArray { clock() } } };
        };
        o["defaults"] = QJsonObject { { "a", "x" } };
        o["pictures"] = QJsonArray {
            with({ { "option:a", "y" }, { "option:b/1", QJsonArray { "1", "2" } } }),
            with({ { "language", QJsonArray { "de", "pt_BR" } } }),
            with({ { "hours", "12" }, { "option:a", "x" } }),
            with({ { "option:a", "x" } }),
            with({ { "option:a", "" } }),
            with({ { "option:c", "" } }),
        };
        write(o);
        const AmbientPicture p = AmbientPicture::read(m_face);
        QVERIFY2(p.state() == AmbientPicture::Read, qPrintable(p.error()));
        const QString a = "/org/asteroidos/watchfaces/face/a", b = "/org/asteroidos/watchfaces/face/b/1";
        const QString c = "/org/asteroidos/watchfaces/face/c";
        QCOMPARE(p.keys(), (QStringList { a, b, c }));
        QCOMPARE(p.choose({ { a, "y" }, { c, "" } }, "pl_PL", false), 5);
        QCOMPARE(p.choose({}, "pl_PL", false), 3);
        QCOMPARE(p.choose({}, "pl_PL", true), 2);
        QCOMPARE(p.choose({ { a, "y" } }, "pl_PL", false), -1);
        QCOMPARE(p.choose({ { a, "y" }, { b, "2" } }, "pl_PL", false), 0);
        QCOMPARE(p.choose({ { a, "y" }, { b, "3" } }, "pl_PL", false), -1);
        QCOMPARE(p.choose({}, "de_AT", false), 1);
        QCOMPARE(p.choose({}, "pt_BR", false), 1);
        QCOMPARE(p.choose({}, "pt_PT", false), 3);
        // set to nothing is not the same as never set
        QCOMPARE(p.choose({ { a, "" } }, "pl_PL", false), 4);
        QCOMPARE(p.choose({ { a, "anything else" } }, "pl_PL", false), -1);
    }

    void cleaned()
    {
        const QSize size(20, 10);
        const QByteArray good = png(filled(20, 10, qRgba(1, 2, 3, 100)));
        QString error;
        const QByteArray clean = AmbientPicture::cleanPng(good, size, &error);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QCOMPARE(QImage::fromData(clean, "PNG").pixel(3, 3), qRgba(1, 2, 3, 100));
        for (qsizetype n = 0; n < good.size(); n++) {
            error.clear();
            QVERIFY(AmbientPicture::cleanPng(good.left(n), size, &error).isEmpty() && !error.isEmpty());
        }
        // what comes after the end is not looked at
        error.clear();
        QCOMPARE(AmbientPicture::cleanPng(good + QByteArray(1000, 'x'), size, &error), clean);
        for (const QSize &other : { QSize(21, 10), QSize(20, 9), QSize(10, 20), QSize() }) {
            error.clear();
            QVERIFY(AmbientPicture::cleanPng(good, other, &error).isEmpty());
        }
        const qsizetype header = 8 + 25;
        const auto with = [&](const QByteArray &extra) { return good.left(header) + extra + good.mid(header); };
        error.clear();
        QCOMPARE(AmbientPicture::cleanPng(with(chunk("zTXt", QByteArray(5000, 'a'))), size, &error), clean);
        QCOMPARE(AmbientPicture::cleanPng(with(chunk("iCCP", "a") + chunk("gAMA", QByteArray(4, 0))), size, &error), clean);
        QVERIFY(error.isEmpty());
        for (const char *type : { "acTL", "fcTL", "fdAT", "ABCD", "IHDR" }) {
            error.clear();
            QVERIFY2(AmbientPicture::cleanPng(with(chunk(type, QByteArray(13, 0))), size, &error).isEmpty() && !error.isEmpty(), type);
        }
        // a length beyond the end, and one that would wrap around
        for (const quint32 length : { 0xffffffffu, 0xfffffff4u, 0x80000000u, 100000u }) {
            QByteArray bad = with(chunk("tEXt", "abc"));
            qToBigEndian(length, bad.data() + header);
            error.clear();
            QVERIFY(AmbientPicture::cleanPng(bad, size, &error).isEmpty());
        }
        // bit depth, color, compression, filter, interlace
        for (const QByteArray &kind : { QByteArray("\x10\6\0\0\0", 5), QByteArray("\x8\0\0\0\0", 5), QByteArray("\x8\4\0\0\0", 5),
                                        QByteArray("\x4\2\0\0\0", 5), QByteArray("\x10\3\0\0\0", 5), QByteArray("\x8\6\1\0\0", 5),
                                        QByteArray("\x8\6\0\1\0", 5), QByteArray("\x8\6\0\0\1", 5), QByteArray("\x8\7\0\0\0", 5) }) {
            QByteArray head(8, 0);
            qToBigEndian<quint32>(20, head.data());
            qToBigEndian<quint32>(10, head.data() + 4);
            error.clear();
            QVERIFY(AmbientPicture::cleanPng(good.left(8) + chunk("IHDR", head + kind) + good.mid(header), size, &error).isEmpty());
        }
        error.clear();
        QVERIFY(AmbientPicture::cleanPng(good.left(header) + chunk("IEND", ""), size, &error).isEmpty());
        // a header that is too short to be looked into, and another one
        error.clear();
        QVERIFY(AmbientPicture::cleanPng(good.left(8) + chunk("IHDR", QByteArray(5, 0)), size, &error).isEmpty());
        QCOMPARE(error, QString("PNG header"));
        error.clear();
        QVERIFY(AmbientPicture::cleanPng(good.left(header) + good.mid(8), size, &error).isEmpty());
        QCOMPARE(error, QString("PNG header"));
        // palettes may be
        QImage palette(20, 10, QImage::Format_Indexed8);
        palette.setColorTable({ qRgb(9, 8, 7), qRgba(1, 1, 1, 0) });
        palette.fill(0);
        error.clear();
        const QImage back = QImage::fromData(AmbientPicture::cleanPng(png(palette), size, &error), "PNG");
        QVERIFY2(error.isEmpty() && back.pixel(1, 1) == qRgb(9, 8, 7), qPrintable(error));
    }

    void pictures()
    {
        AmbientPicture::Decoded d;
        QString error;
        const auto decodes = [&](const QJsonObject &o, const QSize &screen = QSize(450, 450)) {
            write(o);
            const AmbientPicture p = AmbientPicture::read(m_face);
            error.clear();
            return p.state() == AmbientPicture::Read && p.decode(0, screen, &d, &error);
        };
        // black where it is translucent
        put(path("a/24h.png"), png(filled(450, 450, qRgba(200, 100, 0, 51))));
        QVERIFY(decodes(root()));
        QCOMPARE(d.background.pixel(0, 0), qRgb(40, 20, 0));
        QVERIFY(decodes(changed([](QJsonObject &p) { p["background"] = "#102030"; })));
        QCOMPARE(d.background.pixel(449, 0), qRgb(0x10, 0x20, 0x30));
        // cells without alpha, and of a palette with it: always the same format
        put(path("a/digits.png"), png(filled(680, 96, 0).convertToFormat(QImage::Format_RGB888)));
        QVERIFY(decodes(root()));
        QCOMPARE(d.clocks[0].cells.format(), QImage::Format_ARGB32);
        QCOMPARE(d.clocks[0].cells.pixel(0, 0), qRgb(0, 0, 0));
        QImage few(680, 96, QImage::Format_Indexed8);
        few.setColorTable({ qRgba(0, 0, 0, 0), qRgb(10, 20, 30) });
        few.fill(0);
        few.setPixel(68 + 3, 4, 1);
        put(path("a/digits.png"), png(few));
        QVERIFY2(decodes(root()), qPrintable(error));
        QCOMPARE(d.clocks[0].cells.format(), QImage::Format_ARGB32);
        QCOMPARE(qAlpha(d.clocks[0].cells.pixel(0, 0)), 0);
        QCOMPARE(d.clocks[0].cells.pixel(68 + 3, 4), qRgb(10, 20, 30));
        // sizes
        put(path("a/24h.png"), png(filled(449, 450, qRgb(0, 0, 0))));
        QVERIFY(!decodes(root()));
        QCOMPARE(error, QString("size of the PNG"));
        put(path("a/24h.png"), QByteArray(1024 * 1024 + 1, 'x'));
        QVERIFY(!decodes(root()));
        QCOMPARE(error, QString("too large"));
        put(path("a/24h.png"), "");
        QVERIFY(!decodes(root()));
        // pixels that are not there
        const QByteArray whole = png(filled(450, 450, qRgb(1, 2, 3)));
        put(path("a/24h.png"), whole.left(33) + chunk("IDAT", "x") + chunk("IEND", ""));
        QVERIFY(!decodes(root()));
        // brightness: a quarter is the most, with the digits
        put(path("a/24h.png"), png(filled(450, 450, qRgb(62, 62, 62))));
        QVERIFY(decodes(root()));
        put(path("a/24h.png"), png(filled(450, 450, qRgb(65, 65, 65))));
        QVERIFY(!decodes(root()));
        QCOMPARE(error, QString("too bright"));
        put(path("a/24h.png"), png(filled(450, 450, qRgb(60, 60, 60))));
        QImage digits = filled(680, 96, qRgb(255, 255, 255));
        put(path("a/digits.png"), png(digits));
        QVERIFY(!decodes(root()));
        QCOMPARE(error, QString("too bright"));
        // it is the eights that count, and only of digits that are shown
        QImage seven = filled(680, 96, 0);
        seven.fill(qRgb(255, 255, 255));
        for (int y = 0; y < 96; y++) {
            for (int x = 8 * 68; x < 9 * 68; x++) {
                seven.setPixel(x, y, 0);
            }
        }
        put(path("a/digits.png"), png(seven));
        QVERIFY2(decodes(root()), qPrintable(error));
        put(path("a/digits.png"), png(digits));
        put(path("a/24h.png"), png(filled(450, 450, qRgb(55, 55, 55))));
        QVERIFY2(decodes(changed([](QJsonObject &p) {
            QJsonObject c = clock();
            for (const char *digit : { "h1", "m10", "m1" }) {
                c.remove(QLatin1StringView(digit));
            }
            p["clocks"] = QJsonArray { c };
        })), qPrintable(error));
        put(path("a/24h.png"), png(filled(450, 450, qRgb(60, 60, 60))));
        QVERIFY(!decodes(root()));
        // two clocks of the largest cells
        digits = filled(2000, 200, 0);
        put(path("a/digits.png"), png(digits));
        put(path("a/24h.png"), png(filled(450, 450, 0xff000000)));
        QVERIFY(decodes(changed([](QJsonObject &p) {
            QJsonObject c { { "hours", "24" }, { "leadingZero", true }, { "cells", "a/digits.png" },
                            { "cell", QJsonArray { 200, 200 } }, { "h10", QJsonArray { 10, 10 } } };
            p["clocks"] = QJsonArray { c, c };
        })));
        // more than that, with the largest frame
        QJsonObject huge = changed([](QJsonObject &p) {
            QJsonObject c { { "hours", "24" }, { "leadingZero", true }, { "cells", "a/digits.png" },
                            { "cell", QJsonArray { 200, 200 } }, { "h10", QJsonArray { 10, 10 } } };
            p["clocks"] = QJsonArray { c, c };
        });
        huge["size"] = QJsonArray { 1024, 1024 };
        put(path("a/24h.png"), png(filled(1024, 1024, 0xff000000)));
        QVERIFY(decodes(huge, QSize(1024, 1024)));
        // screens, with everything else right
        put(path("a/digits.png"), png(filled(680, 96, 0)));
        put(path("a/24h.png"), png(filled(450, 450, 0xff000000)));
        QVERIFY(decodes(root()) && decodes(root(), QSize(200, 450)) && decodes(root(), QSize(450, 1024)));
        for (const QSize &screen : { QSize(), QSize(0, 0), QSize(-5, 450), QSize(199, 450), QSize(450, 199), QSize(450, 1025),
                                    QSize(1025, 450) }) {
            QVERIFY(!decodes(root(), screen));
            QCOMPARE(error, QString("size of the screen"));
        }
    }

    void scaled_data()
    {
        QTest::addColumn<QSize>("screen");
        for (const QSize &s : { QSize(396, 396), QSize(454, 454), QSize(450, 480), QSize(480, 450), QSize(320, 300), QSize(1000, 1024) }) {
            QTest::addRow("%dx%d", s.width(), s.height()) << s;
        }
    }
    void scaled()
    {
        QFETCH(QSize, screen);
        AmbientPicture::Decoded d;
        QString error;
        // where each digit is, and the corners
        put(path("a/24h.png"), png(filled(450, 450, qRgb(50, 0, 0))));
        const AmbientPicture p = AmbientPicture::read(m_face);
        // 96 of 450 are more than 200 there
        QCOMPARE(p.decode(0, screen, &d, &error), screen.width() < 900);
        if (screen.width() > 900) {
            QCOMPARE(error, QString("size of the digits on this screen"));
            return;
        }
        const double f = qMin(screen.width(), screen.height()) / 450.0;
        QCOMPARE(d.background.size(), screen);
        QCOMPARE(d.background.pixel(screen.width() / 2, screen.height() / 2), qRgb(50, 0, 0));
        QCOMPARE(d.background.pixel(0, 0), screen.width() == screen.height() ? qRgb(50, 0, 0) : qRgb(0, 0, 0));
        QCOMPARE(d.clocks[0].cells.size(), QSize(10 * d.clocks[0].cell.width(), d.clocks[0].cell.height()));
        QVERIFY(d.clocks[0].cell.width() >= 68 * f && d.clocks[0].cell.width() < 68 * f + 1);
        QVERIFY(qAbs(d.clocks[0].at[0].x() - ((screen.width() - 450 * f) / 2 + 77 * f)) <= 2);
        // every digit has its own
        for (int i = 1; i < 10; i++) {
            int most = 0;
            const QImage cell = d.clocks[0].cells.copy(i * d.clocks[0].cell.width(), 0, d.clocks[0].cell.width(), d.clocks[0].cell.height());
            for (int y = 0; y < cell.height(); y++) {
                for (int x = 0; x < cell.width(); x++) {
                    most = qMax(most, qAlpha(cell.pixel(x, y)));
                }
            }
            QVERIFY(most > 20);
        }
    }

    void smallOnSmallScreen()
    {
        put(path("a/digits.png"), png(filled(90, 9, 0)));
        const auto o = [](int w, int h) {
            return changedClock([=](QJsonObject &c) { c["cell"] = QJsonArray { w, h }; });
        };
        AmbientPicture::Decoded d;
        QString error;
        write(o(9, 9));
        QVERIFY(AmbientPicture::read(m_face).decode(0, QSize(396, 396), &d, &error));
        QCOMPARE(d.clocks[0].cell, QSize(8, 8));
        QVERIFY(!AmbientPicture::read(m_face).decode(0, QSize(300, 300), &d, &error));
        QCOMPARE(error, QString("size of the digits on this screen"));
    }

    void edgeOnSmallScreen()
    {
        write(changedClock([](QJsonObject &c) {
            c["h10"] = QJsonArray { 10, 10 };
            c["m1"] = QJsonArray { 372, 344 };
        }));
        AmbientPicture::Decoded d;
        QString error;
        QVERIFY(AmbientPicture::read(m_face).decode(0, QSize(396, 396), &d, &error));
        QVERIFY(d.shift > 0 && d.shift < 10);
        for (const QPoint &at : d.clocks[0].at) {
            QVERIFY(at.x() >= d.shift && at.y() >= d.shift && at.x() + d.clocks[0].cell.width() + d.shift <= 396
                    && at.y() + d.clocks[0].cell.height() + d.shift <= 396);
        }
    }

    // ---- the offload

    void none()
    {
        qunsetenv("AOD_OFFLOAD");
        QVERIFY(!AmbientOffload::create(this));
        qputenv("AOD_OFFLOAD", "0");
        QVERIFY(!AmbientOffload::create(this));
        std::unique_ptr<AmbientOffload> o(offload());
        QVERIFY(o && m_fake);
        m_fake->init = -ENOENT;
        QVERIFY(!offload());
    }

    void withoutFile()
    {
        std::unique_ptr<AmbientOffload> o(offload());
        o->setFace("file:///usr/share/asteroid-launcher/watchfaces/000-default-digital.qml");
        QVERIFY(o->arm(QSize(450, 450)) && m_fake->arms == 1 && m_fake->hour12 == 0 && !m_fake->pictures);
        MDConfItem::put("/org/asteroidos/settings/use-12h-format", true);
        QVERIFY(o->arm(QSize(450, 450)) && m_fake->hour12 == 1);
        m_fake->running = 1;
        QVERIFY(o->running());
        m_fake->running = 0;
        QVERIFY(!o->running());
        o->failed();
        o->disarm();
        QVERIFY(m_fake->fails == 1 && m_fake->disarms == 1);
        // what is refused is not left behind
        QVERIFY(o->arm(QSize(450, 450)));
        m_fake->arm = -EIO;
        QVERIFY(!o->arm(QSize(450, 450)) && m_fake->disarms == 2);
        QVERIFY(!o->arm(QSize(450, 450)) && m_fake->disarms == 2);
        // nor taken back twice
        for (const bool failed : { false, true }) {
            m_fake->arm = 0;
            QVERIFY(o->arm(QSize(450, 450)));
            failed ? o->failed() : o->disarm();
            const int disarms = m_fake->disarms;
            m_fake->arm = -EIO;
            QVERIFY(!o->arm(QSize(450, 450)) && m_fake->disarms == disarms);
        }
        // the same face is no change
        QSignalSpy changed(o.get(), &AmbientOffload::changed);
        o->setFace("file:///usr/share/asteroid-launcher/watchfaces/000-default-digital.qml");
        QVERIFY(changed.isEmpty());
        o->setFace(m_face);
        QCOMPARE(changed.count(), 1);
    }

    void withPicture()
    {
        std::unique_ptr<AmbientOffload> o(offload());
        o->setFace(QUrl::fromLocalFile(m_face).toString());
        QVERIFY(o->arm(QSize(450, 450)));
        QVERIFY(!m_fake->arms && m_fake->pictures == 1 && m_fake->checks == 1);
        const struct aod_picture &p = m_fake->picture;
        QVERIFY(p.width == 450 && p.height == 450 && p.shift == 10 && p.stride == 1800 && p.clock_count == 1 && p.background);
        const struct aod_clock &c = m_fake->clocks[0];
        QVERIFY(c.digits == 15 && c.hours == AOD_HOURS_24 && c.leading_zero == 1 && c.cell_width == 68 && c.cell_height == 96);
        QVERIFY(c.x[AOD_H10] == 77 && c.x[AOD_H1] == 145 && c.x[AOD_M10] == 237 && c.x[AOD_M1] == 305 && c.y[AOD_M1] == 177);
        QVERIFY(c.stride == 2720);
        // B, G, R, A
        const uint8_t *pixel = c.cells + 7 * c.stride + (4 * 68 + 5) * 4;
        QVERIFY(pixel[0] == 30 && pixel[1] == 20 && pixel[2] == 40 && pixel[3] == 200);
        // The next one is not asked again
        QVERIFY(o->arm(QSize(450, 450)) && m_fake->checks == 1 && m_fake->pictures == 2);

        // The option of the face
        QSignalSpy changed(o.get(), &AmbientOffload::changed);
        MDConfItem::put("/org/asteroidos/watchfaces/face/hour_format", "12h");
        QCOMPARE(changed.count(), 1);
        QVERIFY(o->arm(QSize(450, 450)) && m_fake->picture.clock_count == 2 && m_fake->checks == 2);
        QVERIFY(m_fake->clocks[0].hours == AOD_HOURS_12 && m_fake->clocks[0].leading_zero == 0);
        QVERIFY(m_fake->clocks[0].digits == 13 && m_fake->clocks[0].x[AOD_H1] == 0 && m_fake->clocks[0].y[AOD_H1] == 0);
        // One for which there is no picture
        MDConfItem::put("/org/asteroidos/watchfaces/face/hour_format", "other");
        QVERIFY(o->arm(QSize(450, 450)) && m_fake->arms == 1);

        // The language
        write(Ambient::changed([](QJsonObject &p) { p["when"] = QJsonObject { { "language", "de" } }; }));
        QVERIFY(o->refresh() && o->arm(QSize(450, 450)) && m_fake->arms == 2);
        QLocale::setDefault(QLocale("de_AT"));
        const int before = m_fake->pictures;
        QVERIFY(o->arm(QSize(450, 450)) && m_fake->arms == 2 && m_fake->pictures == before + 1);
        write(root());
        QVERIFY(o->refresh());

        // Another screen
        MDConfItem::put("/org/asteroidos/watchfaces/face/hour_format", "24h");
        QVERIFY(o->arm(QSize(396, 396)) && m_fake->picture.width == 396);
        QVERIFY(!o->arm(QSize()));
        QVERIFY(o->arm(QSize(450, 450)));
    }

    void hoursAndLevel()
    {
        write(changedClock([](QJsonObject &c) { c["hours"] = "system"; }));
        std::unique_ptr<AmbientOffload> o(offload());
        o->setFace(m_face);
        QVERIFY(o->arm(QSize(450, 450)) && m_fake->clocks[0].hours == AOD_HOURS_24);
        QSignalSpy changed(o.get(), &AmbientOffload::changed);
        MDConfItem::put("/org/asteroidos/settings/use-12h-format", true);
        QCOMPARE(changed.count(), 1);
        QVERIFY(o->arm(QSize(450, 450)) && m_fake->clocks[0].hours == AOD_HOURS_12);
        const QList<std::pair<QVariant, unsigned>> levels { { 0.5, 5 }, { 0.0, 0 }, { 1.0, 10 }, { 7.0, 10 }, { -3.0, 0 }, { "x", 0 },
                                                          { qQNaN(), 10 }, { qInf(), 10 } };
        for (const auto &[level, shift] : levels) {
            MDConfItem::put("/org/asteroidos/settings/burn-in-protection-level", level);
            QVERIFY(o->arm(QSize(450, 450)) && m_fake->picture.shift <= 10);
            if (!std::isnan(level.toDouble())) {
                QCOMPARE(m_fake->picture.shift, shift);
            }
        }
    }

    void refused()
    {
        std::unique_ptr<AmbientOffload> o(offload());
        o->setFace(m_face);
        QVERIFY(o->arm(QSize(450, 450)));
        m_fake->arm_picture = -ENOTSUP;
        QVERIFY(!o->arm(QSize(450, 450)) && m_fake->disarms == 1 && !m_fake->arms);
        m_fake->arm_picture = 0;
        QVERIFY(o->arm(QSize(450, 450)));
        // Asked once, for each picture
        m_fake->check = -ENOTSUP;
        MDConfItem::put("/org/asteroidos/watchfaces/face/hour_format", "12h");
        const int checks = m_fake->checks, pictures = m_fake->pictures;
        for (int i = 0; i < 5; i++) {
            QVERIFY(!o->arm(QSize(450, 450)));
        }
        QVERIFY(m_fake->checks == checks + 1 && m_fake->pictures == pictures && m_fake->disarms == 2 && !m_fake->arms);
        // until the file is another one
        m_fake->check = 0;
        QVERIFY(!o->arm(QSize(450, 450)));
        put(path("a/digits.png"), png(filled(680, 96, 0)));
        QVERIFY(o->arm(QSize(450, 450)) && m_fake->checks == checks + 2);
        write(changedClock([](QJsonObject &c) { c["hours"] = "system"; }));
        MDConfItem::put("/org/asteroidos/watchfaces/face/hour_format", "24h");
        QVERIFY(o->arm(QSize(450, 450)));
    }

    void brokenFile()
    {
        put(path("ambient.json"), "{");
        std::unique_ptr<AmbientOffload> o(offload());
        o->setFace(m_face);
        QVERIFY(!o->arm(QSize(450, 450)) && !m_fake->arms && !m_fake->pictures && !m_fake->disarms);
        // the pictures are, one of them
        write(root());
        const QByteArray whole = png(filled(450, 450, qRgb(1, 2, 3)));
        put(path("a/24h.png"), whole.left(100));
        QVERIFY(!o->arm(QSize(450, 450)) && !m_fake->arms && !m_fake->pictures);
        // which is copied to its end meanwhile
        put(path("a/24h.png"), whole);
        QVERIFY(o->arm(QSize(450, 450)) && m_fake->pictures == 1);
        m_fake->pictures = 0;
        put(path("a/24h.png"), "x");
        QVERIFY(o->refresh());
        QVERIFY(!o->arm(QSize(450, 450)) && !m_fake->arms && !m_fake->pictures);
        MDConfItem::put("/org/asteroidos/watchfaces/face/hour_format", "12h");
        QVERIFY(o->arm(QSize(450, 450)) && m_fake->pictures == 1);
        // the same size and time, but another file
        struct stat st;
        QVERIFY(!stat(QFile::encodeName(path("a/digits.png")).constData(), &st) && !o->refresh());
        QImage other = filled(680, 96, 0);
        other.setPixelColor(5, 7, QColor(1, 2, 3, 250));
        QByteArray bytes = png(other);
        QVERIFY(bytes.size() <= st.st_size);
        QFile f(path("a/digits.png"));
        QVERIFY(f.open(QIODevice::ReadWrite));
        f.write(bytes + QByteArray(st.st_size - bytes.size(), 0));
        f.flush();
        const struct timespec times[2] = { st.st_atim, st.st_mtim };
        QVERIFY(!futimens(f.handle(), times));
        f.close();
        QVERIFY(o->refresh() && o->arm(QSize(450, 450)) && m_fake->pictures == 2);
        // a later version: as without one
        QJsonObject later = root();
        later["version"] = 2;
        write(later);
        o->refresh();
        QVERIFY(o->arm(QSize(450, 450)) && m_fake->arms == 1);
    }

    // The face goes away in every way there is, while its picture is on
    void faceGone()
    {
        std::unique_ptr<AmbientOffload> o(offload());
        o->setFace(m_face);
        QVERIFY(o->arm(QSize(450, 450)));
        const unsigned background = m_fake->background, digits = m_fake->cells[0];
        QVERIFY(background && digits);
        // its files: what is decoded stays
        QVERIFY(QFile::remove(path("a/24h.png")) && QFile::remove(path("a/digits.png")));
        QVERIFY(o->arm(QSize(450, 450)) && m_fake->background == background && m_fake->cells[0] == digits);
        QVERIFY(QFile::remove(path("ambient.json")));
        QVERIFY(o->arm(QSize(450, 450)) && m_fake->background == background);
        QVERIFY(o->refresh() && !o->refresh());
        QVERIFY(o->arm(QSize(450, 450)) && m_fake->arms == 1);
        // the face itself, as a change of the language does it
        write(root());
        o->refresh();
        for (int i = 0; i < 20; i++) {
            o->setFace("");
            QVERIFY(o->arm(QSize(450, 450)));
            o->setFace(m_face);
            QVERIFY(!o->arm(QSize(450, 450)));
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        }
        // its directory becomes something else
        QVERIFY(QDir(m_dir->filePath("face")).removeRecursively());
        put(m_dir->filePath("face"), "x");
        const int arms = m_fake->arms;
        o->refresh();
        QVERIFY(o->arm(QSize(450, 450)) && m_fake->arms == arms + 1);
    }

    // What an option changes may end what is being called
    void changedWhileChanging()
    {
        std::unique_ptr<AmbientOffload> o(offload());
        o->setFace(m_face);
        int calls = 0;
        connect(o.get(), &AmbientOffload::changed, this, [&] {
            if (calls++ < 10) {
                o->setFace(calls & 1 ? "" : m_face);
                o->arm(QSize(450, 450));
            }
        });
        const auto items = MDConfItem::items.size();
        MDConfItem::put("/org/asteroidos/watchfaces/face/hour_format", "12h");
        QVERIFY(calls >= 2);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(MDConfItem::items.size() <= items);
        connect(o.get(), &AmbientOffload::changed, this, [&] { o->refresh(); });
        write(changedClock([](QJsonObject &c) { c["hours"] = "system"; }));
        o->setFace("x");
        o->setFace(m_face);
        MDConfItem::put("/org/asteroidos/watchfaces/face/hour_format", "24h");
        o.reset();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        MDConfItem::put("/org/asteroidos/watchfaces/face/hour_format", "12h");
        QVERIFY(MDConfItem::items.isEmpty());
    }

    void changeTimes()
    {
        AmbientChange c;
        QCOMPARE(c.limit(5000), time_t(5000));
        QVERIFY(c.request(1000, 5000));
        QCOMPARE(c.limit(5000), time_t(1000));
        // the same once more, before it happened
        QVERIFY(!c.request(1000, 1000) && !c.request(1001, 1000));
        c.done();
        QCOMPARE(c.limit(5000), time_t(5000));
        // the next one in a minute: later, not never
        QVERIFY(c.request(1005, 5000));
        QCOMPARE(c.limit(5000), time_t(1060));
        QVERIFY(!c.request(1030, 1060));
        QCOMPARE(c.limit(1040), time_t(1040));
        c.done();
        // unless one comes anyway
        QVERIFY(!c.request(1070, 1120) && !c.request(1070, 1100));
        QCOMPARE(c.limit(5000), time_t(5000));
        QVERIFY(c.request(1070, 1121));
        QCOMPARE(c.limit(5000), time_t(1120));
        c.done();
        QVERIFY(c.request(3000, 5000));
        QCOMPARE(c.limit(5000), time_t(3000));
        c.done();
        // the clock was set back: that minute is not waited for
        QVERIFY(c.request(100, 700));
        QCOMPARE(c.limit(5000), time_t(100));
        // none is due at all
        AmbientChange none;
        QVERIFY(!none.request(1000, 0));
    }

    void oldLibrary()
    {
        std::unique_ptr<AmbientOffload> o(offload());
        QVERIFY(o && m_fake);
        void *library = dlopen("libaodoffload.so.0", RTLD_NOW);
        if (dlsym(library, "aod_offload_api")) {
            QSKIP("with the library of now");
        }
        QSignalSpy changed(o.get(), &AmbientOffload::changed);
        o->setFace(m_face);
        QVERIFY(!o->refresh());
        QVERIFY(o->arm(QSize(450, 450)) && m_fake->arms == 1);
        put(path("ambient.json"), "{");
        QVERIFY(!o->refresh());
        MDConfItem::put("/org/asteroidos/settings/use-12h-format", true);
        QVERIFY(o->arm(QSize(450, 450)) && m_fake->arms == 2 && m_fake->hour12 == 1);
        QVERIFY(changed.isEmpty());
    }

    // For the fuzzer
    void seeds()
    {
        const QString to = qEnvironmentVariable("SEEDS");
        if (to.isEmpty()) {
            QSKIP("no SEEDS");
        }
        QImage both = filled(450, 450, 0xff000000);
        const auto seed = [&](const char *name, const QJsonObject &o, const QImage &image) {
            const QByteArray json = QJsonDocument(o).toJson(QJsonDocument::Compact).replace("a/digits.png", "a.png").replace("a/24h.png", "#101010");
            QByteArray head(2, 0);
            qToLittleEndian<quint16>(json.size(), head.data());
            put(to + '/' + name, head + json + png(image));
        };
        seed("cells", root(), filled(680, 96, qRgba(100, 100, 100, 50)));
        seed("background", changed([](QJsonObject &p) { p["background"] = "a.png"; }), both);
        // sizes in the header that are not true, and data for more than there is room for
        const auto raw = [&](const char *name, const QByteArray &file) {
            QJsonObject o = changed([](QJsonObject &p) { p["background"] = "a.png"; });
            const QByteArray json = QJsonDocument(o).toJson(QJsonDocument::Compact).replace("a/digits.png", "a.png").replace("a/24h.png", "#101010");
            QByteArray head(2, 0);
            qToLittleEndian<quint16>(json.size(), head.data());
            put(to + '/' + name, head + json + file);
        };
        const auto header = [](quint32 w, quint32 h) {
            QByteArray bytes(8, 0);
            qToBigEndian(w, bytes.data());
            qToBigEndian(h, bytes.data() + 4);
            return QByteArray("\x89PNG\r\n\x1a\n", 8) + chunk("IHDR", bytes + QByteArray("\x8\6\0\0\0", 5));
        };
        const QByteArray end = chunk("IEND", "");
        raw("huge", header(0x7fffffff, 0x7fffffff) + chunk("IDAT", qCompress(QByteArray(1000, 0)).mid(4)) + end);
        raw("large", header(65535, 65535) + chunk("IDAT", qCompress(QByteArray(1000, 0)).mid(4)) + end);
        raw("bomb", header(450, 450) + chunk("IDAT", qCompress(QByteArray(15 << 20, 0)).mid(4)) + end);
        raw("text bomb", header(450, 450) + chunk("zTXt", QByteArray("a\0\0", 3) + qCompress(QByteArray(15 << 20, 0)).mid(4))
            + chunk("IDAT", qCompress(QByteArray((450 * 4 + 1) * 450, 0)).mid(4)) + end);
        seed("system", changedClock([](QJsonObject &c) { c["hours"] = "system"; }), filled(680, 96, 0));
    }
};

QTEST_MAIN(Ambient)
#include "tst_ambient.moc"
