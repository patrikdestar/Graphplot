// Copyright (c) 2026 Justinas Minkevicius. All rights reserved. See LICENSE.
#include "DecimatedCurve.h"

#include <QPaintDevice>
#include <algorithm>
#include <cmath>

namespace gp {

namespace {

bool isFinite(const QPointF& p) { return std::isfinite(p.x()) && std::isfinite(p.y()); }

}  // namespace

QVector<QPointF> decimatePolyline(const QVector<QPointF>& points, double scale)
{
    const qsizetype n = points.size();
    QVector<QPointF> out;
    out.reserve(n);
    qsizetype i = 0;
    while (i < n) {
        const QPointF& p = points[i];
        if (!isFinite(p)) {  // a gap: drawn exactly as before
            out.append(p);
            ++i;
            continue;
        }
        const double column = std::floor(p.x() * scale);
        qsizetype lo = i, hi = i, last = i;
        while (last + 1 < n) {
            const QPointF& q = points[last + 1];
            if (!isFinite(q) || std::floor(q.x() * scale) != column) break;
            ++last;
            if (q.y() < points[lo].y()) lo = last;
            if (q.y() > points[hi].y()) hi = last;
        }
        // first <= min(lo, hi) <= max(lo, hi) <= last: emit in data order, once each.
        const qsizetype keep[4] = {i, std::min(lo, hi), std::max(lo, hi), last};
        qsizetype previous = -1;
        for (qsizetype k : keep)
            if (k != previous) out.append(points[k]), previous = k;
        i = last + 1;
    }
    return out;
}

void DecimatedCurve::drawCurveLine(QCPPainter* painter, const QVector<QPointF>& lines) const
{
    // Exports paint with pmNoCaching (QCustomPlot::toPixmap / toPainter) and
    // vector files also with pmVectorized: they get the full line, drawn as
    // by QCPCurve. Dashed or dotted pens follow the path length, so they are
    // left alone on screen too.
    const QCPPainter::PainterModes modes = painter->modes();
    const bool onScreen = !modes.testFlag(QCPPainter::pmNoCaching) && !modes.testFlag(QCPPainter::pmVectorized);
    if (!onScreen || painter->pen().style() != Qt::SolidLine) {
        QCPCurve::drawCurveLine(painter, lines);
        return;
    }
    double scale = painter->device() ? painter->device()->devicePixelRatioF() : 1.0;
    const QTransform& wt = painter->worldTransform();
    scale *= std::hypot(wt.m11(), wt.m12());
    if (!(scale > 0)) scale = 1.0;
    // As QCPGraph's adaptive sampling: worth it from about two points per column.
    const QCPAxisRect* rect = keyAxis() ? keyAxis()->axisRect() : nullptr;
    const double columns = rect ? rect->width() * scale : 0.0;
    const QVector<QPointF> drawn =
        columns > 0 && lines.size() >= 2 * columns ? decimatePolyline(lines, scale) : lines;

    // A wide pen (QCustomPlot draws 1 px pens cosmetic, which is fast) goes
    // through Qt's stroker, which is many times slower on one long zig-zag
    // path than on short pieces. With round caps and joins the pieces cover
    // the same shape; with an opaque colour they differ only in a few
    // antialiased edge pixels where two pieces meet.
    const QPen& pen = painter->pen();
    const bool wide = !pen.isCosmetic() && !qFuzzyCompare(pen.widthF(), 1.0);
    const bool piecewise = wide && pen.color().alpha() == 255 && pen.capStyle() == Qt::RoundCap &&
                           pen.joinStyle() == Qt::RoundJoin;
    constexpr qsizetype kPiece = 16;  // segments per piece (8..64 measure alike)
    if (!piecewise || drawn.size() <= kPiece + 1) {
        QCPCurve::drawCurveLine(painter, drawn);
        return;
    }
    QVector<QPointF> piece;
    piece.reserve(kPiece + 1);
    for (qsizetype first = 0; first + 1 < drawn.size(); first += kPiece) {
        const qsizetype end = std::min(drawn.size(), first + kPiece + 1);  // shares its last point with the next
        piece.resize(0);
        for (qsizetype k = first; k < end; ++k) piece.append(drawn[k]);
        QCPCurve::drawCurveLine(painter, piece);
    }
}

}  // namespace gp
