#pragma once
#include <QMap>
#include <QVariant>
struct LipstickCompositorWindow { QVariantMap windowProperties() const { return {}; } };
struct LipstickCompositor {
    static LipstickCompositor *instance() { static LipstickCompositor compositor; return &compositor; }
    QMap<int, LipstickCompositorWindow *> m_windows;
    int topmostWindowId() const { return 0; }
};
