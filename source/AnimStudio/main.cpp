#include "MainWindow.h"
#include "Theme.h"

#include <QApplication>
#include <QIcon>

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    app.setApplicationName("Anim Studio");
    app.setOrganizationName("AnimStudio");
    Theme::Apply(app);
    app.setWindowIcon(QIcon(Theme::Icon("body", 64, Theme::Accent, 1.0)));

    MainWindow window;
    window.show();
    window.OpenFromArguments(app.arguments());
    return app.exec();
}
