/*
 * The language of the next session, with the launcher's real localemanager.cpp
 * and keptlanguage.cpp.
 */
#include <QtTest>
#include <QTemporaryDir>
#include <sys/stat.h>
#include <unistd.h>

#include "keptlanguage.h"
#include "localemanager.h"

class Language : public QObject
{
    Q_OBJECT

    QTemporaryDir *m_dir = nullptr;
    QString m_languages, m_config, m_file;

    void write(const QString &path, const QByteArray &content)
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(content);
    }
    QByteArray read()
    {
        QFile file(m_file);
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray("none");
    }
    bool keep(const QString &code) { return KeptLanguage::keep(code, m_languages, m_config); }
    QStringList entries()
    {
        return QDir(m_config + "/environment.d").entryList(QDir::AllEntries | QDir::System | QDir::Hidden | QDir::NoDotAndDotDot);
    }
    static int mode(const QString &path)
    {
        struct stat st;
        return lstat(QFile::encodeName(path).constData(), &st) == 0 ? st.st_mode & 07777 : -1;
    }

private slots:
    void init()
    {
        m_dir = new QTemporaryDir;
        m_languages = m_dir->filePath("languages");
        m_config = m_dir->filePath("home/.config");
        m_file = m_config + "/environment.d/50-language.conf";
        QVERIFY(QDir().mkpath(m_languages) && QDir().mkpath(m_dir->filePath("home")));
        write(m_languages + "/pl.conf", "Name=Polski\nLocaleCode=pl.utf8\n");
        write(m_languages + "/en_GB.conf", "Name=English\nLocaleCode=en_GB.utf8\n");
        write(m_languages + "/zh.conf", "Name=Chinese\nLocaleCode=zh_Hans.utf8\n");
        write(m_languages + "/evil.conf", "Name=Evil\nLocaleCode=\"pl.utf8\\nLD_PRELOAD=x\"\n");
        write(m_languages + "/empty.conf", "Name=Empty\nLocaleCode=\n");
        write(m_languages + "/README", "LocaleCode=readme.utf8\n");
    }
    void cleanup()
    {
        chmod(QFile::encodeName(m_config + "/environment.d").constData(), 0700);
        delete m_dir;
    }

    void writes()
    {
        QVERIFY(keep("pl.utf8"));
        QCOMPARE(read(), QByteArray("LANG=pl.utf8\n"));
        QCOMPARE(mode(m_file), 0600);
        QCOMPARE(mode(m_config), 0700);
        QCOMPARE(mode(m_config + "/environment.d"), 0700);
        QVERIFY(keep("en_GB.utf8"));
        QCOMPARE(read(), QByteArray("LANG=en_GB.utf8\n"));
        QCOMPARE(entries(), QStringList("50-language.conf"));
    }
    void existingDirectoryKeepsItsMode()
    {
        QVERIFY(QDir().mkpath(m_config + "/environment.d"));
        chmod(QFile::encodeName(m_config).constData(), 0755);
        write(m_config + "/environment.d/10-mine.conf", "FOO=1\n");
        QVERIFY(keep("pl.utf8"));
        QCOMPARE(mode(m_config), 0755);
        QCOMPARE(entries(), QStringList({ "10-mine.conf", "50-language.conf" }));
    }
    void sameIsNotWrittenAgain()
    {
        QVERIFY(keep("pl.utf8"));
        struct stat before, after;
        stat(QFile::encodeName(m_file).constData(), &before);
        QVERIFY(keep("pl.utf8"));
        stat(QFile::encodeName(m_file).constData(), &after);
        QCOMPARE(after.st_ino, before.st_ino);
    }

    void refused_data()
    {
        QTest::addColumn<QString>("code");
        for (const char *code : { "", "xx.utf8", "pl", "PL.utf8", "pl.utf8 ", " pl.utf8", "pl.utf8\n", "\npl.utf8", "pl.utf8\r",
                                  "pl.utf8\nLD_PRELOAD=x", "pl.utf8\\nLD_PRELOAD=x", "$HOME", "${PATH}", "pl.utf8;x", "\"pl.utf8\"",
                                  "pl.utf8'", "pl.utf8 FOO=1", "../pl", "readme.utf8", "pl=utf8", "#pl", "pl\\" })
            QTest::newRow(code) << code;
        QTest::newRow("nul") << QString("pl.utf8") + QChar(0);
        QTest::newRow("letter that looks alike") << QString::fromUtf8("рl.utf8");
        QTest::newRow("line separator") << QString("pl.utf8") + QChar(0x2028);
        QTest::newRow("long") << QString(100000, 'a');
    }
    void refused()
    {
        QFETCH(QString, code);
        QVERIFY(!keep(code));
        QVERIFY(!QFileInfo::exists(m_config));
        QVERIFY(keep("pl.utf8"));
        QVERIFY(!keep(code));
        QCOMPARE(read(), QByteArray("LANG=pl.utf8\n"));
    }
    void noLanguages()
    {
        QVERIFY(QDir(m_languages).removeRecursively());
        QVERIFY(!keep("pl.utf8"));
    }
    void removedLanguage()
    {
        QVERIFY(keep("pl.utf8"));
        QVERIFY(QFile::remove(m_languages + "/pl.conf"));
        QVERIFY(!keep("pl.utf8"));
        QCOMPARE(read(), QByteArray("LANG=pl.utf8\n"));
        QVERIFY(keep("en_GB.utf8"));
        QCOMPARE(read(), QByteArray("LANG=en_GB.utf8\n"));
    }

    void replaces_data()
    {
        QTest::addColumn<int>("kind");
        QTest::newRow("empty") << 0;
        QTest::newRow("garbage") << 1;
        QTest::newRow("other variables") << 2;
        QTest::newRow("no access") << 3;
        QTest::newRow("link") << 4;
        QTest::newRow("dangling link") << 5;
        QTest::newRow("fifo") << 6;
        QTest::newRow("the same and more") << 7;
        QTest::newRow("link to the same") << 8;
    }
    void replaces()
    {
        QFETCH(int, kind);
        QVERIFY(QDir().mkpath(m_config + "/environment.d"));
        const QByteArray file = QFile::encodeName(m_file), target = QFile::encodeName(m_dir->filePath("target"));
        switch (kind) {
        case 0: write(m_file, ""); break;
        case 1: write(m_file, QByteArray(100000, '\0')); break;
        case 2: write(m_file, "FOO=1\nLANG=en_GB.utf8\n"); break;
        case 3: write(m_file, "LANG=en_GB.utf8\n"); chmod(file, 0); break;
        case 4: write(target, "target"); QCOMPARE(symlink(target, file), 0); break;
        case 5: QCOMPARE(symlink("/nowhere/file", file), 0); break;
        case 6: QCOMPARE(mkfifo(file, 0600), 0); break;
        case 7: write(m_file, "LANG=pl.utf8\nFOO=1\n"); break;
        case 8: write(target, "LANG=pl.utf8\n"); QCOMPARE(symlink(target, file), 0); break;
        }
        QVERIFY(keep("pl.utf8"));
        QVERIFY(QFileInfo(m_file).isFile() && !QFileInfo(m_file).isSymLink());
        QCOMPARE(read(), QByteArray("LANG=pl.utf8\n"));
        QCOMPARE(mode(m_file), 0600);
        if (kind == 4) {
            QFile t(target);
            QVERIFY(t.open(QIODevice::ReadOnly));
            QCOMPARE(t.readAll(), QByteArray("target"));
        }
    }
    void directoryInItsPlace()
    {
        QVERIFY(QDir().mkpath(m_file + "/full"));
        QVERIFY(!keep("pl.utf8"));
        QCOMPARE(entries(), QStringList("50-language.conf"));
    }
    void fileInPlaceOfTheDirectory()
    {
        QVERIFY(QDir().mkpath(m_config));
        write(m_config + "/environment.d", "x");
        QVERIFY(!keep("pl.utf8"));
    }
    void noAccess()
    {
        if (geteuid() == 0)
            QSKIP("root has access");
        QVERIFY(keep("pl.utf8"));
        chmod(QFile::encodeName(m_config + "/environment.d").constData(), 0500);
        QVERIFY(!keep("en_GB.utf8"));
        QCOMPARE(read(), QByteArray("LANG=pl.utf8\n"));
        QCOMPARE(entries(), QStringList("50-language.conf"));
    }
    void fullDisk()
    {
        const QString small = qEnvironmentVariable("SMALL_DISK");
        if (small.isEmpty())
            QSKIP("no small disk");
        m_config = small + "/.config";
        m_file = m_config + "/environment.d/50-language.conf";
        QVERIFY(keep("pl.utf8"));
        QFile fill(small + "/fill");
        QVERIFY(fill.open(QIODevice::WriteOnly | QIODevice::Unbuffered));
        while (fill.write(QByteArray(4096, 'x')) > 0) { }
        QVERIFY(!keep("en_GB.utf8"));
        QCOMPARE(read(), QByteArray("LANG=pl.utf8\n"));
        fill.remove();
        QVERIFY(keep("en_GB.utf8"));
        QCOMPARE(entries(), QStringList("50-language.conf"));
    }

    // What settings, the first run and the phone's service call
    void selectLocale()
    {
        const QString home = m_dir->filePath("home");
        qputenv("HOME", QFile::encodeName(home));
        qunsetenv("XDG_CONFIG_HOME");
        qputenv("LANG", "en_GB.utf8");
        LocaleManager manager(static_cast<HomeApplication *>(qApp));
        QSignalSpy changed(&manager, &LocaleManager::localeChanged);

        manager.selectLocale("pl.utf8");
        QCOMPARE(read(), QByteArray("LANG=pl.utf8\n"));
        QCOMPARE(changed.count(), 1);
        QCOMPARE(qgetenv("LANG"), QByteArray("pl.utf8"));
        QCOMPARE(QLocale().name(), QString("pl_PL"));

        // Nothing to change in this session, but the file is gone
        QVERIFY(QFile::remove(m_file));
        manager.selectLocale("pl.utf8");
        QCOMPARE(read(), QByteArray("LANG=pl.utf8\n"));
        QCOMPARE(changed.count(), 1);

        // Not a language to choose: for this session only, as before
        manager.selectLocale("sv.utf8x");
        QCOMPARE(read(), QByteArray("LANG=pl.utf8\n"));
        QCOMPARE(changed.count(), 2);

        // No way to write: for this session only
        QVERIFY(QDir(m_config).removeRecursively());
        write(m_config, "x");
        manager.selectLocale("en_GB.utf8");
        QCOMPARE(changed.count(), 3);
        QCOMPARE(qgetenv("LANG"), QByteArray("en_GB.utf8"));
    }
};

int main(int argc, char **argv)
{
    HomeApplication app(argc, argv);
    Language test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_language.moc"
