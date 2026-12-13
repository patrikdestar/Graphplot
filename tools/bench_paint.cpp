// Copyright (c) 2026 Justinas Minkevicius. All rights reserved. See LICENSE.
// Paint-time benchmark: opens a figure (.gpfig) and times what interaction
// costs - full replots while panning, the same with only the data or only the
// decorations, end-to-end mouse drags and wheel zooms.
//
//   bench_paint <figure.gpfig> [frames]
//
// Run it with the platform the user sees (default) for real numbers, or with
// QT_QPA_PLATFORM=offscreen for a headless comparison. QT_SCALE_FACTOR
// emulates a high-DPI screen.
#include "gui/FigureWindow.h"
#include "model/Style.h"
#include "render/PlotRenderer.h"
#include "qcustomplot.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QMouseEvent>
#include <QWheelEvent>
#include <algorithm>
#include <cstdio>
#include <vector>

using namespace gp;

namespace {

struct Stats {
    double median = 0, mean = 0, p90 = 0, max = 0;
};

Stats summarize(std::vector<double> v)
{
    Stats s;
    if (v.empty()) return s;
    std::sort(v.begin(), v.end());
    s.median = v[v.size() / 2];
    s.p90 = v[std::min(v.size() - 1, size_t(v.size() * 0.9))];
    s.max = v.back();
    for (double x : v) s.mean += x;
    s.mean /= double(v.size());
    return s;
}

void print(const char* what, const std::vector<double>& ms)
{
    const Stats s = summarize(ms);
    std::printf("%-34s median %7.2f ms  mean %7.2f  p90 %7.2f  max %7.2f  (%zu frames)\n", what, s.median, s.mean,
                s.p90, s.max, ms.size());
}

// Pans by a small step per frame (back and forth, so the view stays on the
// data) and times one immediate replot per frame.
std::vector<double> timePan(PlotRenderer* r, QCustomPlot* plot, int frames)
{
    const ViewRange home = r->viewRange();
    const double step = (home.xmax - home.xmin) * 0.004;
    std::vector<double> ms;
    QElapsedTimer t;
    for (int i = 0; i < frames; ++i) {
        const int k = (i % 50) < 25 ? (i % 25) : 25 - (i % 25);
        ViewRange v = home;
        v.xmin += k * step;
        v.xmax += k * step;
        r->setViewRange(v);
        t.start();
        plot->replot(QCustomPlot::rpImmediateRefresh);
        ms.push_back(t.nsecsElapsed() / 1e6);
    }
    r->setViewRange(home);
    plot->replot(QCustomPlot::rpImmediateRefresh);
    return ms;
}

void sendMouse(QWidget* w, QEvent::Type type, QPointF pos, Qt::MouseButton button, Qt::MouseButtons buttons)
{
    QMouseEvent e(type, pos, w->mapToGlobal(pos), button, buttons, Qt::NoModifier);
    QApplication::sendEvent(w, &e);
}

// A real drag through the event path: press, many moves (each followed by
// the event loop pass that paints the queued replot), release.
std::vector<double> timeDrag(PlotRenderer* r, QCustomPlot* plot, int frames)
{
    const QRect ar = r->axisRect()->rect();
    const QPointF start(ar.center());
    std::vector<double> ms;
    sendMouse(plot, QEvent::MouseButtonPress, start, Qt::MiddleButton, Qt::MiddleButton);
    QApplication::processEvents();
    QElapsedTimer t;
    for (int i = 1; i <= frames; ++i) {
        const int k = (i % 60) < 30 ? (i % 30) : 30 - (i % 30);
        const QPointF p = start + QPointF(4.0 * k + 6, 1.0 * (k % 3));
        t.start();
        sendMouse(plot, QEvent::MouseMove, p, Qt::NoButton, Qt::MiddleButton);
        QApplication::processEvents();
        ms.push_back(t.nsecsElapsed() / 1e6);
    }
    sendMouse(plot, QEvent::MouseButtonRelease, start, Qt::MiddleButton, Qt::NoButton);
    QApplication::processEvents();
    return ms;
}

std::vector<double> timeWheel(PlotRenderer* r, QCustomPlot* plot, int frames)
{
    const ViewRange home = r->viewRange();
    const QPointF at(r->axisRect()->rect().center());
    std::vector<double> ms;
    QElapsedTimer t;
    for (int i = 0; i < frames; ++i) {
        const int delta = i % 2 == 0 ? 120 : -120;  // in and out again: stays at the overview
        QWheelEvent e(at, plot->mapToGlobal(at), QPoint(), QPoint(0, delta), Qt::NoButton, Qt::NoModifier,
                      Qt::NoScrollPhase, false);
        t.start();
        QApplication::sendEvent(plot, &e);
        QApplication::processEvents();
        ms.push_back(t.nsecsElapsed() / 1e6);
    }
    r->setViewRange(home);
    plot->replot(QCustomPlot::rpImmediateRefresh);
    return ms;
}

}  // namespace

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc < 2) {
        std::fprintf(stderr, "usage: bench_paint <figure.gpfig> [frames]\n");
        return 2;
    }
    const int frames = argc > 2 ? std::max(10, std::atoi(argv[2])) : 200;
    reloadDefaultStyle(nullptr);
    FigureWindow w;
    QString err;
    if (!w.loadFigure(QString::fromLocal8Bit(argv[1]), &err)) {
        std::fprintf(stderr, "cannot open: %s\n", qPrintable(err));
        return 1;
    }
    w.show();
    for (int i = 0; i < 20; ++i) QApplication::processEvents();
    QCustomPlot* plot = w.plot();
    PlotRenderer* r = w.renderer();
    plot->replot(QCustomPlot::rpImmediateRefresh);  // warm-up (label caches, layout)

    qsizetype points = 0;
    for (int i = 0; i < plot->plottableCount(); ++i)
        if (auto* p = dynamic_cast<QCPPlottableInterface1D*>(plot->plottable(i))) points += p->dataCount();
    std::printf("figure: %s\nplot %dx%d px, device pixel ratio %.2f, %d plottables, %lld points, platform %s\n",
                argv[1], plot->width(), plot->height(), plot->devicePixelRatioF(), plot->plottableCount(),
                static_cast<long long>(points), qPrintable(QGuiApplication::platformName()));
    for (int i = 0; i < plot->plottableCount(); ++i)
        std::printf("  plottable %d: %s\n", i, plot->plottable(i)->metaObject()->className());

    print("replot while panning (full)", timePan(r, plot, frames));
    // Only the data: hide every layer except the plottables' own (and the
    // background, which holds the axis rect the plottables belong to).
    {
        QList<QPair<QCPLayer*, bool>> saved;
        for (int i = 0; i < plot->layerCount(); ++i) {
            QCPLayer* l = plot->layer(i);
            saved << qMakePair(l, l->visible());
            l->setVisible(l->name() == "main" || l->name() == "fills" || l->name() == "background");
        }
        print("replot, data layers only", timePan(r, plot, frames));
        for (const auto& s : saved) s.first->setVisible(s.second);
    }
    // Only the decorations: hide the plottables.
    {
        QList<QCPAbstractPlottable*> shown;
        for (int i = 0; i < plot->plottableCount(); ++i)
            if (plot->plottable(i)->visible()) shown << plot->plottable(i), plot->plottable(i)->setVisible(false);
        print("replot, without data", timePan(r, plot, frames));
        for (auto* p : shown) p->setVisible(true);
    }
    print("mouse drag (event + paint)", timeDrag(r, plot, frames));
    print("wheel zoom (event + paint)", timeWheel(r, plot, std::max(20, frames / 4)));
    return 0;
}
