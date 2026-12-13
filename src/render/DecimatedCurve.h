// Copyright (c) 2026 Justinas Minkevicius. All rights reserved. See LICENSE.
// Screen-only decimation of dense curves (e.g. NMR spectra with decreasing x,
// which QCPGraph cannot take and QCPCurve would otherwise draw point by point).
#pragma once

#include "qcustomplot.h"

#include <QPointF>
#include <QVector>

namespace gp {

// Reduces a polyline given in pixel coordinates: each run of consecutive
// points that falls into one pixel column is replaced by its first, lowest,
// highest and last point (in their original order). The reduced line covers
// the same pixels, so every peak keeps its maximum and every dip its minimum.
// Non-finite points (gaps in the line) are kept as they are. `scale` is device
// pixels per unit of x, so columns are device pixels on high-DPI screens.
QVector<QPointF> decimatePolyline(const QVector<QPointF>& points, double scale = 1.0);

// A QCPCurve whose line is drawn decimated per device-pixel column while it is
// painted on screen (the plot's paint buffers), which keeps panning and
// zooming dense curves fast. Exports (PNG/JPG/SVG/PDF, clipboard) paint with
// QCPPainter::pmNoCaching and still get every point, so files are unchanged.
// On screen, wide opaque lines are also stroked in short pieces (Qt's stroker
// is very slow on one long zig-zag path). Fills, symbols and non-solid lines
// are drawn as by QCPCurve.
class DecimatedCurve : public QCPCurve {
public:
    using QCPCurve::QCPCurve;

protected:
    void drawCurveLine(QCPPainter* painter, const QVector<QPointF>& lines) const override;
};

}  // namespace gp
