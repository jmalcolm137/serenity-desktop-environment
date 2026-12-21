/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// Qt 6 toolkit-theme probe for scripts/run-toolkit-theme-test.sh.
//
//   qt6-theme-probe            print palette/font/style and exit
//   qt6-theme-probe linger     stay mapped briefly for a screenshot
//   qt6-theme-probe --watch    wait for a live palette change and report it

#include <QApplication>
#include <QFontInfo>
#include <QPalette>
#include <QPushButton>
#include <QStyle>
#include <QStyleHints>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>
#include <cstdio>
#include <cstring>

int main(int argc, char** argv)
{
    bool linger = false;
    bool watch = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "linger") == 0)
            linger = true;
        else if (std::strcmp(argv[i], "--watch") == 0)
            watch = true;
    }

    QApplication app(argc, argv);
    QWidget window;
    window.setWindowTitle("SDE Qt6 Theme Probe");
    window.resize(360, 220);
    auto* layout = new QVBoxLayout(&window);
    layout->setContentsMargins(12, 12, 12, 12);
    layout->addWidget(new QPushButton("Button", &window));
    window.show();

    auto palette = app.palette();
    auto font = app.font();
    printf("style=%s\n", qPrintable(app.style()->objectName()));
    printf("scheme=%d\n", static_cast<int>(app.styleHints()->colorScheme()));
    printf("window=%s\n", qPrintable(palette.color(QPalette::Window).name()));
    printf("text=%s\n", qPrintable(palette.color(QPalette::WindowText).name()));
    printf("base=%s\n", qPrintable(palette.color(QPalette::Base).name()));
    printf("base_text=%s\n", qPrintable(palette.color(QPalette::Text).name()));
    printf("button=%s\n", qPrintable(palette.color(QPalette::Button).name()));
    printf("button_text=%s\n", qPrintable(palette.color(QPalette::ButtonText).name()));
    printf("highlight=%s\n", qPrintable(palette.color(QPalette::Highlight).name()));
    printf("highlight_text=%s\n", qPrintable(palette.color(QPalette::HighlightedText).name()));
    printf("tooltip=%s\n", qPrintable(palette.color(QPalette::ToolTipBase).name()));
    printf("tooltip_text=%s\n", qPrintable(palette.color(QPalette::ToolTipText).name()));
    printf("link=%s\n", qPrintable(palette.color(QPalette::Link).name()));
    printf("visited=%s\n", qPrintable(palette.color(QPalette::LinkVisited).name()));
    printf("font_family=%s\n", qPrintable(QFontInfo(font).family()));
    printf("font_point_size=%.2f\n", QFontInfo(font).pointSizeF());
    printf("ready=1\n");
    fflush(stdout);

    if (watch) {
        QString last = palette.color(QPalette::Window).name();
        int ticks = 0;
        auto timer = new QTimer(&app);
        QObject::connect(timer, &QTimer::timeout, [&]() {
            auto current = app.palette();
            auto now = current.color(QPalette::Window).name();
            if (now != last) {
                printf("changed window=%s\nbase=%s\n", qPrintable(now), qPrintable(current.color(QPalette::Base).name()));
                fflush(stdout);
                app.exit(0);
                return;
            }
            if (++ticks > 50)
                app.exit(1);
        });
        timer->start(100);
        return app.exec();
    }

    QTimer::singleShot(linger ? 2500 : 100, &app, &QCoreApplication::quit);
    return app.exec();
}
