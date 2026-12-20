// As much of the real one as LocaleManager needs
#include <QCoreApplication>

class HomeApplication : public QCoreApplication
{
public:
    using QCoreApplication::QCoreApplication;
};
