/*
 * Any ambient.json and any pictures, through the launcher's real ambientpicture.cpp. What it
 * takes has to pass the real library, which is linked in with its model of the kernel.
 *
 * An input is the length of the JSON in two bytes, the JSON, and what all its files are.
 */
#include "ambientpicture.h"

#include <QDir>
#include <QGuiApplication>
#include <QTemporaryDir>

#include <cstdlib>
#include <fcntl.h>
#include <unistd.h>

extern "C" {
#include "aod_offload.h"
int model_take(const struct aod_picture *picture);
}

static QTemporaryDir *dir;
static unsigned long taken;

static void put(const QString &name, const uint8_t *data, size_t size)
{
    const int f = open(QFile::encodeName(dir->filePath(name)).constData(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (f < 0 || write(f, data, size) != ssize_t(size)) {
        abort();
    }
    close(f);
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static QGuiApplication *app;
    if (!app) {
        static int argc = 1;
        static char name[] = "fuzz", *argv[] = { name, nullptr };
        qputenv("QT_QPA_PLATFORM", "offscreen");
        app = new QGuiApplication(argc, argv);
        qInstallMessageHandler([](QtMsgType, const QMessageLogContext &, const QString &) { });
        dir = new QTemporaryDir("/dev/shm/ambient-XXXXXX");
        dir->setAutoRemove(false);
        if (!QDir(dir->path()).mkdir("face")) {
            abort();
        }
    }
    if (size < 2) {
        return 0;
    }
    const size_t json = qMin<size_t>(data[0] | data[1] << 8, size - 2);
    put("face/ambient.json", data + 2, json);
    put("face/a.png", data + 2 + json, size - 2 - json);

    const AmbientPicture picture = AmbientPicture::read(dir->filePath("face.qml"));
    if (picture.changed()) {
        abort();
    }
    const QStringList keys = picture.keys();
    QHash<QString, QString> values;
    for (const QString &key : keys) {
        values[key] = "24h";
    }
    for (bool hour12 : { false, true }) {
        if (picture.choose(values, "pl_PL", hour12) >= 0 && picture.state() != AmbientPicture::Read) {
            abort();
        }
    }
    for (const QSize &screen : { QSize(450, 450), QSize(396, 396), QSize(454, 480), QSize(), QSize(199, 5000) }) {
        for (int i = -1; i < 3; i++) {
            AmbientPicture::Decoded d;
            QString error;
            if (!picture.decode(i, screen, &d, &error)) {
                if (error.isEmpty() || !d.background.isNull() || !d.clocks.isEmpty()) {
                    abort();
                }
                continue;
            }
            if (d.background.size() != screen || d.clocks.isEmpty() || d.clocks.size() > 2) {
                abort();
            }
            if (screen != QSize(450, 450)) {
                continue;
            }
            aod_clock clocks[2] = {};
            aod_picture p = {};
            p.size = sizeof(p);
            p.width = p.height = 450;
            p.shift = d.shift;
            p.stride = d.background.bytesPerLine();
            p.background = d.background.constBits();
            p.clock_count = d.clocks.size();
            for (int c = 0; c < d.clocks.size(); c++) {
                const auto &from = std::as_const(d.clocks)[c];
                clocks[c].size = sizeof(clocks[c]);
                for (int n = 0; n < AmbientPicture::Digits; n++) {
                    clocks[c].digits |= unsigned(from.shown[n]) << n;
                    clocks[c].x[n] = from.at[n].x();
                    clocks[c].y[n] = from.at[n].y();
                }
                clocks[c].hours = from.hours == AmbientPicture::Twelve;
                clocks[c].leading_zero = from.leadingZero;
                clocks[c].cell_width = from.cell.width();
                clocks[c].cell_height = from.cell.height();
                clocks[c].stride = from.cells.bytesPerLine();
                clocks[c].cells = from.cells.constBits();
                p.clocks[c] = &clocks[c];
            }
            if (model_take(&p)) {
                abort();
            }
            taken++;
        }
    }
    return 0;
}

#ifdef SELF
int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        QFile file(argv[i]);
        if (file.open(QIODevice::ReadOnly)) {
            const QByteArray content = file.readAll();
            LLVMFuzzerTestOneInput(reinterpret_cast<const uint8_t *>(content.constData()), content.size());
        }
    }
    printf("%d inputs, %lu pictures taken\n", argc - 1, taken);
    return taken ? 0 : 1;
}
#endif
