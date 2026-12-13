// Copyright (c) 2026 Justinas Minkevicius. All rights reserved. See LICENSE.
#include "PlotRenderer.h"

#include "DisplayTheme.h"

#include "ColorBar.h"
#include "ContourPlottable.h"
#include "DecimatedCurve.h"
#include "PeakOverlay.h"
#include "RichElements.h"
#include "qcustomplot.h"
#include <QTimeZone>

#include <algorithm>
#include <limits>
#include <cmath>

namespace gp {

namespace {

// Tick-label number format of a linear axis from the style's "formatter":
// sci = 1.5x10^3 ("gbc"), plain = 1500 ("g"), auto = 1.5.10^3 only when needed.
// Log axes keep their own "eb" (powers of ten) format.
void applyNumberFormat(QCPAxis* axis, const Style& st)
{
    if (axis->scaleType() != QCPAxis::stLinear) return;
    axis->setNumberFormat(st.formatter == "sci" ? "gbc" : st.formatter == "plain" ? "g" : "gbd");
    axis->setNumberPrecision(st.formatter == "plain" ? 10 : 6);
}

const QColor kRegionFill(0x2a, 0x78, 0xd6, 38);
const QColor kRegionEdge(0x2a, 0x78, 0xd6, 160);
const QColor kHighlight(0x2a, 0x78, 0xd6);

Qt::PenStyle toPenStyle(LineStyle s)
{
    switch (s) {
    case LineStyle::Solid: return Qt::SolidLine;
    case LineStyle::Dash: return Qt::DashLine;
    case LineStyle::Dot: return Qt::DotLine;
    case LineStyle::DashDot: return Qt::DashDotLine;
    case LineStyle::None: return Qt::NoPen;
    }
    return Qt::SolidLine;
}

// Date / time tick labels for x values in Unix seconds (UTC); the format
// follows the visible span, from years down to milliseconds.
class DateTicker : public QCPAxisTickerDateTime {
public:
    DateTicker()
    {
        setTimeZone(QTimeZone::utc());
        setTickCount(5);
    }

protected:
    // Below a day: steps on whole clock units (1, 2, 5, 10, 15, 30 s; min; 1, 2,
    // 3, 6, 12 h) or decimal fractions of a second, so labels are exact times.
    double getTickStep(const QCPRange& range) override
    {
        const double raw = range.size() / std::max(1.0, double(tickCount()) + 1e-10);
        if (raw >= 43200) return QCPAxisTickerDateTime::getTickStep(range);
        mDateStrategy = dsNone;
        static const double units[] = {1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 900, 1800,
                                       3600, 7200, 10800, 21600, 43200};
        if (raw >= 1) {
            for (double u : units)
                if (u >= raw) return u;
            return 43200;
        }
        const double mag = std::pow(10.0, std::floor(std::log10(raw)));
        for (double m : {1.0, 2.0, 5.0, 10.0})
            if (m * mag >= raw) return m * mag;
        return mag * 10;
    }

public:
    void generate(const QCPRange& range, const QLocale& locale, QChar formatChar, int precision,
                  QVector<double>& ticks, QVector<double>* subTicks, QVector<QString>* tickLabels) override
    {
        QCPAxisTickerDateTime::generate(range, locale, formatChar, precision, ticks, subTicks, nullptr);
        if (!tickLabels) return;
        // The label format follows the tick step (not the visible span), so
        // neighbouring ticks never get the same label.
        const double step = ticks.size() > 1 ? ticks[1] - ticks[0] : range.size();
        const bool manyDays = range.size() > 86400.0;
        const char* fmt = step >= 360 * 86400.0 ? "yyyy"
                          : step >= 27 * 86400.0 ? "yyyy-MM"
                          : step >= 86400.0      ? "yyyy-MM-dd"
                          : step >= 60           ? (manyDays ? "MM-dd hh:mm" : "hh:mm")
                          : step >= 1            ? "hh:mm:ss"
                                                 : "hh:mm:ss.zzz";
        tickLabels->clear();
        for (double t : ticks)
            tickLabels->push_back(QDateTime::fromMSecsSinceEpoch(qint64(std::llround(t * 1000.0)), QTimeZone::utc())
                                      .toString(QString::fromLatin1(fmt)));
    }
};

// Log axis ticks. Over less than about a decade the powers of ten give one or
// no tick and mantissas rounded by the "10^n" format repeat ("2·10^0" twice),
// so short ranges get evenly spaced round ticks with plain numbers instead.
class LogTicker : public QCPAxisTickerLog {
public:
    LogTicker()
    {
        setLogBase(10);
        setSubTickCount(8);
    }
    void generate(const QCPRange& range, const QLocale& locale, QChar formatChar, int precision,
                  QVector<double>& ticks, QVector<double>* subTicks, QVector<QString>* tickLabels) override
    {
        const double ratio = range.lower > 0 ? range.upper / range.lower : 0;
        // Mantissa series from coarse to fine; the first with two or more ticks
        // in range is used (well spread on a log axis), evenly spaced ticks
        // only for less than a factor 3.
        auto series = [&](std::initializer_list<double> ms) {
            QVector<double> out;
            const int k0 = int(std::floor(std::log10(range.lower))), k1 = int(std::ceil(std::log10(range.upper)));
            for (int k = k0; k <= k1; ++k)
                for (double m : ms) {
                    const double t = m * std::pow(10.0, k);
                    if (t >= range.lower * (1 - 1e-9) && t <= range.upper * (1 + 1e-9)) out << t;
                }
            return out;
        };
        if (ratio > 0 && ratio < 3) {
            m_linear.setTickCount(tickCount());
            m_linear.generate(range, locale, 'g', 6, ticks, subTicks, nullptr);
        } else if (ratio > 0 && ratio < 100) {
            ticks = series({1.0, 2.0, 5.0});
            if (ticks.size() < 2) ticks = series({1.0, 2.0, 3.0, 5.0});
            if (ticks.size() < 2) ticks = series({1, 2, 3, 4, 5, 6, 7, 8, 9});
            if (subTicks) {
                subTicks->clear();
                for (double t : series({1, 2, 3, 4, 5, 6, 7, 8, 9}))
                    if (!ticks.contains(t)) *subTicks << t;
            }
        } else {
            QCPAxisTickerLog::generate(range, locale, formatChar, precision, ticks, subTicks, tickLabels);
            return;
        }
        if (tickLabels) *tickLabels = labelsFor(ticks, locale);
    }

    // One format for the whole axis: plain decimals when every tick is in an
    // everyday range, otherwise mantissa·10^n for all; with enough digits that
    // neighbouring labels differ.
    static QVector<QString> labelsFor(const QVector<double>& ticks, const QLocale& locale)
    {
        QVector<QString> out;
        if (ticks.isEmpty()) return out;
        double minStep = std::numeric_limits<double>::infinity(), maxAbs = 0;
        bool plainRange = true;
        for (int i = 0; i < ticks.size(); ++i) {
            const double a = std::abs(ticks[i]);
            maxAbs = std::max(maxAbs, a);
            if (a != 0 && (a < 1e-5 || a >= 1e7)) plainRange = false;
            if (i > 0) minStep = std::min(minStep, std::abs(ticks[i] - ticks[i - 1]));
        }
        if (!std::isfinite(minStep) || minStep <= 0) minStep = maxAbs > 0 ? maxAbs : 1;
        auto trim = [&locale](QString s) {
            if (s.contains(locale.decimalPoint())) {
                while (s.endsWith('0')) s.chop(1);
                if (s.endsWith(locale.decimalPoint())) s.chop(1);
            }
            return s;
        };
        if (plainRange) {
            const int decimals = std::clamp(int(std::ceil(-std::log10(minStep))) + 1, 0, 12);
            for (double t : ticks) out << trim(locale.toString(t, 'f', decimals));
        } else {
            const int digits = std::clamp(int(std::ceil(std::log10(maxAbs / minStep))) + 1, 1, 14);
            for (double t : ticks) {
                QString e = locale.toString(t, 'e', digits);  // "1.2345e+07", drawn as 1.2345·10^7
                const int k = e.indexOf('e');
                out << trim(e.left(k)) + e.mid(k);
            }
        }
        return out;
    }

private:
    QCPAxisTicker m_linear;
};

// A figure-wide axis label (supxlabel / supylabel), drawn in the space the
// figure layout reserves below / left of all panels; the y label is rotated.
class FigureLabelItem : public QCPAbstractItem {
public:
    FigureLabelItem(QCustomPlot* plot, bool vertical) : QCPAbstractItem(plot), m_vertical(vertical)
    {
        setClipToAxisRect(false);
        setSelectable(false);
    }
    QString text;
    QFont font;
    QColor color;
    QPointF centre;
    double selectTest(const QPointF&, bool, QVariant*) const override { return -1; }
    double thickness() const { return text.isEmpty() ? 0 : QFontMetricsF(font).height() + 6; }

protected:
    void draw(QCPPainter* painter) override
    {
        if (text.isEmpty()) return;
        painter->save();
        painter->setFont(font);
        painter->setPen(color);
        painter->translate(centre);
        if (m_vertical) painter->rotate(-90);
        const QFontMetricsF fm(font);
        const double w = fm.horizontalAdvance(text) + 4, h = fm.height();
        painter->drawText(QRectF(-w / 2, -h / 2, w, h), Qt::AlignCenter, text);
        painter->restore();
    }

private:
    bool m_vertical;
};

// Annotation arrow that starts at the edge of its label's box (plus a small
// gap) instead of at the text anchor, so the shaft never crosses the text.
class TextArrow : public QCPItemLine {
public:
    TextArrow(QCustomPlot* plot, const RichTextItem* text) : QCPItemLine(plot), m_text(text) {}

protected:
    void draw(QCPPainter* painter) override
    {
        QPointF a = start->pixelPosition();
        const QPointF b = end->pixelPosition();
        if (m_text) {
            const QRectF box = m_text->boxRect().adjusted(-3, -3, 3, 3);
            if (box.contains(b)) return;  // the target is under the text: nothing to point at
            if (box.contains(a)) {
                // Leave the box along the line: the smallest t at which a + t (b - a) exits.
                const QPointF d = b - a;
                double t = 1.0;
                if (d.x() > 0) t = std::min(t, (box.right() - a.x()) / d.x());
                if (d.x() < 0) t = std::min(t, (box.left() - a.x()) / d.x());
                if (d.y() > 0) t = std::min(t, (box.bottom() - a.y()) / d.y());
                if (d.y() < 0) t = std::min(t, (box.top() - a.y()) / d.y());
                a += t * d;
            }
        }
        if (QLineF(a, b).length() < 4) return;
        painter->setPen(selected() ? selectedPen() : pen());
        painter->setBrush(Qt::NoBrush);
        painter->drawLine(QLineF(a, b));
        const QCPVector2D dir = QCPVector2D(b) - QCPVector2D(a);
        head().draw(painter, QCPVector2D(b), dir);
    }

private:
    const RichTextItem* m_text;
};

// A regular polygon (or star) path; QCustomPlot draws custom paths scaled
// by size / 6, so a radius of 3 gives about the size of the built-in symbols.
QPainterPath polygonPath(int corners, double rotationDeg, double innerRatio = 0.0)
{
    QPainterPath path;
    const int n = innerRatio > 0 ? 2 * corners : corners;
    for (int k = 0; k < n; ++k) {
        const double r = (innerRatio > 0 && k % 2) ? 3.2 * innerRatio : 3.2;
        const double a = (rotationDeg - 90.0 + 360.0 * k / n) * M_PI / 180.0;
        const QPointF p(r * std::cos(a), r * std::sin(a));
        if (k == 0) path.moveTo(p);
        else path.lineTo(p);
    }
    path.closeSubpath();
    return path;
}

QCPScatterStyle makeScatterStyle(ScatterShape s, const QPen& pen, const QBrush& brush, double size)
{
    switch (s) {
    case ScatterShape::None: return QCPScatterStyle(QCPScatterStyle::ssNone, pen, brush, size);
    case ScatterShape::Circle: return QCPScatterStyle(QCPScatterStyle::ssCircle, pen, brush, size);
    case ScatterShape::Square: return QCPScatterStyle(QCPScatterStyle::ssSquare, pen, brush, size);
    case ScatterShape::Triangle: return QCPScatterStyle(polygonPath(3, 0), pen, brush, size);
    case ScatterShape::Cross: return QCPScatterStyle(QCPScatterStyle::ssCross, pen, brush, size);
    case ScatterShape::Plus: return QCPScatterStyle(QCPScatterStyle::ssPlus, pen, brush, size);
    case ScatterShape::Diamond: return QCPScatterStyle(QCPScatterStyle::ssDiamond, pen, brush, size);
    case ScatterShape::TriangleDown: return QCPScatterStyle(polygonPath(3, 180), pen, brush, size);
    case ScatterShape::TriangleLeft: return QCPScatterStyle(polygonPath(3, 270), pen, brush, size);
    case ScatterShape::TriangleRight: return QCPScatterStyle(polygonPath(3, 90), pen, brush, size);
    case ScatterShape::Star: return QCPScatterStyle(polygonPath(5, 0, 0.45), pen, brush, size);
    case ScatterShape::Pentagon: return QCPScatterStyle(polygonPath(5, 0), pen, brush, size);
    case ScatterShape::Hexagon: return QCPScatterStyle(polygonPath(6, 0), pen, brush, size);
    case ScatterShape::Point: return QCPScatterStyle(QCPScatterStyle::ssDisc, pen, brush, std::max(2.0, size * 0.45));
    }
    return QCPScatterStyle(QCPScatterStyle::ssNone, pen, brush, size);
}

// Tick labels: optional real minus sign ("−") as in typeset documents.
class StyledTicker : public QCPAxisTicker {
public:
    bool unicodeMinus = true;

    void generate(const QCPRange& range, const QLocale& locale, QChar formatChar, int precision,
                  QVector<double>& ticks, QVector<double>* subTicks, QVector<QString>* tickLabels) override
    {
        QCPAxisTicker::generate(range, locale, formatChar, precision, ticks, subTicks, nullptr);
        if (!tickLabels) return;
        // Data far from zero (1e6 + 0.25 steps): enough significant digits that
        // neighbouring ticks never print the same number.
        int digits = precision;
        if (ticks.size() > 1) {
            const double step = std::abs(ticks[1] - ticks[0]);
            double maxAbs = 0;
            for (double t : ticks) maxAbs = std::max(maxAbs, std::abs(t));
            if (step > 0 && maxAbs > 0)
                digits = std::clamp(int(std::ceil(std::log10(maxAbs / step))) + 2, precision, 15);
        }
        *tickLabels = createLabelVector(ticks, locale, formatChar, digits);
    }

protected:
    QString getTickLabel(double tick, const QLocale& locale, QChar formatChar, int precision) override
    {
        QString s = QCPAxisTicker::getTickLabel(tick, locale, formatChar, precision);
        // Leave exponent notation to QCustomPlot's "beautiful powers" parser.
        if (unicodeMinus && !s.contains('e')) s.replace('-', QChar(0x2212));
        return s;
    }
};

Qt::PenStyle gridPenStyle(const QString& s)
{
    if (s == "--") return Qt::DashLine;
    if (s == ":") return Qt::DotLine;
    if (s == "-.") return Qt::DashDotLine;
    return Qt::SolidLine;
}

Qt::Alignment locToAlignment(const QString& loc)
{
    Qt::Alignment a;
    a |= loc.contains("upper") ? Qt::AlignTop : loc.contains("lower") ? Qt::AlignBottom : Qt::AlignVCenter;
    a |= loc.contains("left") ? Qt::AlignLeft : loc.contains("right") ? Qt::AlignRight : Qt::AlignHCenter;
    return a;
}

// QCPGraph needs increasing, finite x; anything else is drawn as a QCPCurve.
bool isSorted(const QVector<double>& v)
{
    for (qsizetype i = 0; i < v.size(); ++i) {
        if (!std::isfinite(v[i])) return false;
        if (i > 0 && v[i] < v[i - 1]) return false;
    }
    return true;
}

QString fmt(double v) { return QString::number(v, 'g', 6); }

// Pads a range so data does not touch the frame; handles degenerate ranges.
void padRange(double& lo, double& hi, double fraction)
{
    if (!(hi > lo)) {
        const double c = lo;
        const double d = (c == 0.0) ? 1.0 : std::abs(c) * 0.1;
        lo = c - d;
        hi = c + d;
        return;
    }
    const double pad = (hi - lo) * fraction;
    lo -= pad;
    hi += pad;
}

}  // namespace

PlotRenderer::PlotRenderer(PlotModel* model, QCustomPlot* plot, QObject* parent)
    : PlotRenderer(model, plot, plot->axisRect(), true, parent)
{
}

PlotRenderer::PlotRenderer(PlotModel* model, QCustomPlot* plot, QCPAxisRect* rect, PlotRenderer* host,
                           QObject* parent)
    : PlotRenderer(model, plot, rect, false, parent)
{
    m_twinHost = host;
    host->m_twin = this;
    // The data's y axis is the right one; the twin's own x axes and left
    // axis are invisible (the host draws the frame, grid and x axis).
    std::swap(m_y, m_y2);
    for (QCPAxis* a : {m_x, m_x2, m_y2}) a->setVisible(false);
    m_y->setVisible(true);
    m_y->setTickLabels(true);
    m_rect->setBackground(Qt::NoBrush);
    m_x->setRange(host->m_x->range());
    // The twin follows the host's x range (and vice versa), and autoscaling
    // either fits both panels' x data.
    connect(host->m_x, qOverload<const QCPRange&>(&QCPAxis::rangeChanged), m_x,
            qOverload<const QCPRange&>(&QCPAxis::setRange));
    connect(m_x, qOverload<const QCPRange&>(&QCPAxis::rangeChanged), host->m_x,
            qOverload<const QCPRange&>(&QCPAxis::setRange));
    host->m_shareX << this;
    m_shareX << host;
    m_axisLabels->setYOnRight(host->m_rect);  // its label sits right of its tick labels
    // Not part of any layout: after each layout pass, cover the host's plot area.
    connect(m_plot, &QCustomPlot::afterLayout, this, [this] {
        m_rect->setOuterRect(m_twinHost->m_rect->rect());
        m_rect->update(QCPLayoutElement::upPreparation);  // tick positions and labels
        m_rect->update(QCPLayoutElement::upLayout);       // its legend and axes
        // Exports lay out without a replot (no beforeReplot): measure the right
        // axis now and, if the host needs another margin, lay out again.
        if (measureTwinMargin()) {
            QCPLayoutGrid* layout = m_plot->plotLayout();
            layout->update(QCPLayoutElement::upPreparation);
            layout->update(QCPLayoutElement::upMargins);
            layout->update(QCPLayoutElement::upLayout);
            m_rect->setOuterRect(m_twinHost->m_rect->rect());
            m_rect->update(QCPLayoutElement::upPreparation);
            m_rect->update(QCPLayoutElement::upLayout);
            if (m_twinHost->m_legendBest) m_twinHost->placeLegendBest();
        }
        if (m_legendBest) placeLegendBest();              // after the host's legend
    });
    connect(m_plot, &QCustomPlot::beforeReplot, this, &PlotRenderer::updateTwinMargin);
    applyStyle();
    applyAxesInfo();
    // Copying the host's x range above is not a user limit: the shared x
    // follows the data as the host's does, the twin's own y starts fresh.
    m_followX = host->m_followX;
    m_followY = true;
}

void PlotRenderer::updateTwinMargin()
{
    if (measureTwinMargin()) m_plot->replot(QCustomPlot::rpQueuedReplot);
}

bool PlotRenderer::measureTwinMargin()
{
    if (!m_twinHost || !m_panelVisible) return false;
    // Tick labels and label of the right axis need room in the host's right margin.
    // Width of the right axis: outward ticks, tick labels and the axis label.
    const QFontMetrics fm(m_y->tickLabelFont());
    int labels = 0;
    for (const QString& t : m_y->tickVectorLabels()) labels = std::max(labels, fm.horizontalAdvance(t));
    if (labels == 0) labels = fm.horizontalAdvance("0.000");  // before the first layout
    const int need = std::max(0, m_y->tickLengthOut()) + m_y->tickLabelPadding() + labels + 6 +
                     int(std::ceil(m_axisLabels->ySize().height()));
    if (need == m_twinHost->m_twinMargin) return false;
    m_twinHost->m_twinMargin = need;
    m_twinHost->updateRightPadding();
    return true;
}

void PlotRenderer::updateRightPadding()
{
    // Plot area | twin's right axis (ticks, labels, label) | colour bar.
    m_y2->setPadding(m_colorBarWidth + m_twinMargin);
    if (m_colorBar) m_colorBar->setOffset(m_twin ? m_twinMargin : 0);
    if (m_twin) m_twin->m_axisLabels->setRightBand(m_twinMargin);
}

PlotRenderer::PlotRenderer(PlotModel* model, QCustomPlot* plot, QCPAxisRect* rect, bool primary,
                           QObject* parent)
    : QObject(parent), m_model(model), m_plot(plot), m_rect(rect), m_primary(primary)
{
    m_rect->setupFullAxesBox(true);  // closed frame: creates top/right axes if needed
    // QCustomPlot puts only its default axis rect on the "background" layer;
    // others would paint their background over the grid / image / region layers.
    m_rect->setLayer(QLatin1String("background"));
    m_x = m_rect->axis(QCPAxis::atBottom);
    m_y = m_rect->axis(QCPAxis::atLeft);
    m_x2 = m_rect->axis(QCPAxis::atTop);
    m_y2 = m_rect->axis(QCPAxis::atRight);
    m_legend = (rect == plot->axisRect() && plot->legend) ? plot->legend : new QCPLegend;
    setupAppearance();

    connect(m_model, &PlotModel::datasetAdded, this, &PlotRenderer::onDatasetAdded);
    connect(m_model, &PlotModel::datasetRemoved, this, &PlotRenderer::onDatasetRemoved);
    connect(m_model, &PlotModel::datasetAppearanceChanged, this, [this](ObjectId id) {
        applyDatasetAppearance(id);
        syncLegend();
        replot();
    });
    connect(m_model, &PlotModel::datasetDataChanged, this, [this](ObjectId id) {
        applyDatasetData(id);
        if ((m_followX || m_followY) && m_autoHome)
            autoscale(m_followX, m_followY);  // live data stays in view until the user zooms
        replot();
    });
    connect(m_model, &PlotModel::matrixAdded, this, &PlotRenderer::onMatrixAdded);
    connect(m_model, &PlotModel::matrixRemoved, this, &PlotRenderer::onMatrixRemoved);
    connect(m_model, &PlotModel::matrixAppearanceChanged, this, [this](ObjectId id) {
        applyMatrixAppearance(id);
        syncLegend();
        replot();
    });
    connect(m_model, &PlotModel::matrixDataChanged, this, [this](ObjectId id) {
        applyMatrixData(id);
        if ((m_followX || m_followY) && m_autoHome) autoscale(m_followX, m_followY);  // as for lines
        replot();
    });
    for (auto sig : {&PlotModel::peakAdded, &PlotModel::peakRemoved, &PlotModel::peakChanged})
        connect(m_model, sig, this, [this](ObjectId id) {
            if (m_highlight.kind == ObjectKind::Peak && m_highlight.id == id && !m_model->peak(id))
                m_highlight = {};
            replotObjectLayers();
        });
    connect(m_model, &PlotModel::markerAdded, this, &PlotRenderer::onMarkerAdded);
    connect(m_model, &PlotModel::markerRemoved, this, &PlotRenderer::onMarkerRemoved);
    connect(m_model, &PlotModel::markerChanged, this, [this](ObjectId id) {
        applyMarker(id);
        replotObjectLayers();
    });
    connect(m_model, &PlotModel::annotationAdded, this, &PlotRenderer::onAnnotationAdded);
    connect(m_model, &PlotModel::annotationRemoved, this, &PlotRenderer::onAnnotationRemoved);
    connect(m_model, &PlotModel::annotationChanged, this, [this](ObjectId id) {
        applyAnnotation(id);
        replotObjectLayers();
    });
    connect(m_model, &PlotModel::regionChanged, this, [this] {
        applyRegion();
        replotObjectLayers();
    });
    connect(DisplayTheme::instance(), &DisplayTheme::changed, this, &PlotRenderer::refreshAppearance);
    connect(m_model, &PlotModel::styleChanged, this, [this] {
        applyStyle();
        replot();
    });
    connect(m_model, &PlotModel::axesInfoChanged, this, [this] {
        applyAxesInfo();
        replot();
    });

    // A view change that is not an autoscale (zoom, pan, typed limits, a
    // linked panel) stops following the data.
    connect(m_x, qOverload<const QCPRange&>(&QCPAxis::rangeChanged), this, [this] {
        if (!m_autoscaling) m_followX = false;
        updateAnnotationVisibility();
        emit viewChanged();
    });
    connect(m_y, qOverload<const QCPRange&>(&QCPAxis::rangeChanged), this, [this] {
        if (!m_autoscaling) m_followY = false;
        updateAnnotationVisibility();
        emit viewChanged();
    });

    // legend.loc 'best': placed after every layout pass, which also runs for
    // exports at their own size (so the choice fits the exported geometry).
    connect(m_plot, &QCustomPlot::afterLayout, this, [this] {
        // Tick counts and end-label margins depend on each other: settle them
        // within this pass (a few rounds at most).
        for (int round = 0; round < 3; ++round) {
            fitTickCounts();
            if (!fitEndLabels()) break;
        }
        // A legend taller than its panel (tiny timeline rows) would cover the
        // neighbours: shown only when it fits.
        if (m_legend->visible() != (m_legendWanted && legendFits())) m_legend->setVisible(m_legendWanted && legendFits());
        if (m_legendBest && !m_twinHost) placeLegendBest();
    });

    rebuildAll();
}

PlotRenderer::~PlotRenderer() = default;

void PlotRenderer::bindItem(QCPAbstractItem* item)
{
    // Items default to the plot's first axes; tie them to this panel.
    for (QCPItemPosition* pos : item->positions()) {
        pos->setAxes(m_x, m_y);
        pos->setAxisRect(m_rect);
    }
    item->setClipAxisRect(m_rect);
}

void PlotRenderer::setPanelVisible(bool visible)
{
    if (visible == m_panelVisible) return;
    m_panelVisible = visible;
    // Axes, plottables and the inset legend follow the axis rect's visibility.
    m_rect->setVisible(visible);
    m_axisLabels->setVisible(visible);
    if (m_twin) m_twin->setPanelVisible(visible);  // a twin shows / hides with its host
    m_peaks->setVisible(visible);
    if (m_colorBar) m_colorBar->setVisible(false);  // re-shown by updateColorBar()
    for (int i = 0; i < m_plot->itemCount(); ++i) {
        QCPAbstractItem* it = m_plot->item(i);
        if (it->clipAxisRect() == m_rect) it->setVisible(visible);
    }
    updateAnnotationVisibility();
    if (visible) {
        // Re-apply per-object visibility rules (empty labels, inactive region, ...).
        applyStyle();
        applyRegion();
        updateColorBar();
    }
}

void PlotRenderer::setupAppearance()
{
    QCustomPlot* p = m_plot;
    p->setAntialiasedElements(QCP::aePlottables | QCP::aeItems | QCP::aeLegendItems |
                              QCP::aeAxes | QCP::aeOther);
    p->setNotAntialiasedElements(QCP::aeGrid);  // crisp 1-px grid lines
    p->setPlottingHints(QCP::phCacheLabels | QCP::phImmediateRefresh);
    p->setInteractions({});  // all interaction is handled by InteractionController
    p->setAutoAddPlottableToLegend(false);  // legends are built by syncLegend() per panel
    for (QCPAxis* axis : m_rect->axes()) {
        auto ticker = QSharedPointer<StyledTicker>::create();
        axis->setTicker(ticker);
        axis->grid()->setZeroLinePen(Qt::NoPen);
    }
    m_x2->grid()->setVisible(false);
    m_y2->grid()->setVisible(false);
    if (m_legend->parent() == nullptr || !m_rect->insetLayout()->elements(false).contains(m_legend)) {
        // QCustomPlot's default legend lives in the default axis rect; other
        // panels get their own legend in their inset layout.
        m_rect->insetLayout()->addElement(m_legend, Qt::AlignTop | Qt::AlignRight);
        m_legend->setLayer("legend");
    }
    // The same inset as QCustomPlot gives its default panel, so every
    // panel's legend sits away from the frame.
    m_rect->insetLayout()->setMargins(QMargins(12, 12, 12, 12));
    m_legend->setVisible(true);
    m_legend->setIconSize(24, 10);
    m_legend->setSelectableParts(QCPLegend::spNone);

    // Rich-text axis labels (drawn on the "axes" layer) and header row.
    m_axisLabels = new RichAxisLabels(p, m_rect);
    m_axisLabels->setLayer("axes");
    m_header = new HeaderElement(p, m_rect);
    m_insideLabel = new RichTextItem(p);
    bindItem(m_insideLabel);
    m_insideLabel->setLayer("legend");
    m_insideLabel->setSelectable(false);
    m_insideLabel->position->setType(QCPItemPosition::ptAxisRectRatio);

    // Dedicated layers: the region is drawn below the curves, markers and
    // annotations above them. Both are buffered so that dragging an object
    // only repaints that layer, independent of how much data is plotted.
    // Colour-map images sit directly above the grid, below everything else.
    // Layers are shared by all axes of a figure: create them only once.
    if (!p->layer("images")) {
        p->addLayer("images", p->layer("grid"), QCustomPlot::limAbove);
        p->addLayer("regions", p->layer("images"), QCustomPlot::limAbove);
        p->addLayer("objects", p->layer("main"), QCustomPlot::limAbove);
    }
    // Filled areas (bars, fill_between, histograms) below the lines, as in
    // matplotlib (patches below lines). Added for figures made before it existed too.
    if (!p->layer("fills")) p->addLayer("fills", p->layer("regions"), QCustomPlot::limAbove);
    // Every panel's grid on the grid layer (axis rects made after the first
    // put it on the current layer, above images): images cover the grid in all panels.
    for (QCPAxis* a : m_rect->axes()) {
        a->grid()->setLayer(QLatin1String("grid"));
        a->setLayer(QLatin1String("axes"));
    }
    m_imageLayer = p->layer("images");
    m_regionLayer = p->layer("regions");
    m_objectLayer = p->layer("objects");
    m_regionLayer->setMode(QCPLayer::lmBuffered);
    m_objectLayer->setMode(QCPLayer::lmBuffered);

    // Region visual (hidden until a region is selected).
    auto makeRegionLine = [&]() {
        auto* l = new QCPItemStraightLine(p);
        bindItem(l);
        l->setLayer(m_regionLayer);
        QPen pen(kRegionEdge, 1);
        pen.setCosmetic(true);
        l->setPen(pen);
        l->setSelectable(false);
        l->point1->setTypeY(QCPItemPosition::ptAxisRectRatio);
        l->point2->setTypeY(QCPItemPosition::ptAxisRectRatio);
        l->setVisible(false);
        return l;
    };
    m_region.rect = new QCPItemRect(p);
    bindItem(m_region.rect);
    m_region.rect->setLayer(m_regionLayer);
    m_region.rect->setPen(Qt::NoPen);
    m_region.rect->setBrush(kRegionFill);
    m_region.rect->setSelectable(false);
    m_region.rect->topLeft->setTypeY(QCPItemPosition::ptAxisRectRatio);
    m_region.rect->bottomRight->setTypeY(QCPItemPosition::ptAxisRectRatio);
    m_region.rect->setVisible(false);
    m_peaks = new PeakOverlay(p, m_x, m_y, m_model);
    m_peaks->setLayer(m_objectLayer);

    // Diagonal y = x (plot coordinates on both axes), below the curves.
    m_diagonal = new QCPItemStraightLine(p);
    bindItem(m_diagonal);
    m_diagonal->setLayer(m_regionLayer);
    m_diagonal->setSelectable(false);
    QPen diagPen(QColor(0x52, 0x51, 0x4e), 1, Qt::DashLine);
    diagPen.setCosmetic(true);
    m_diagonal->setPen(diagPen);
    m_diagonal->point1->setCoords(0, 0);
    m_diagonal->point2->setCoords(1, 1);
    m_diagonal->setVisible(false);

    m_region.minEdge = makeRegionLine();
    m_region.maxEdge = makeRegionLine();
    m_region.label = new QCPItemText(p);
    bindItem(m_region.label);
    m_region.label->setLayer(m_objectLayer);
    m_region.label->position->setTypeY(QCPItemPosition::ptAxisRectRatio);
    m_region.label->setPositionAlignment(Qt::AlignBottom | Qt::AlignHCenter);
    m_region.label->setColor(QColor(0x0b, 0x0b, 0x0b));
    m_region.label->setPadding(QMargins(4, 2, 4, 2));
    m_region.label->setBrush(QColor(255, 255, 255, 220));
    m_region.label->setPen(QPen(kRegionEdge));
    m_region.label->setClipToAxisRect(true);
    m_region.label->setVisible(false);
}

void PlotRenderer::rebuildAll()
{
    applyStyle();
    for (const auto& d : m_model->datasets()) onDatasetAdded(d.id);
    for (const auto& m : m_model->matrices()) onMatrixAdded(m.id);
    for (const auto& m : m_model->markers()) onMarkerAdded(m.id);
    for (const auto& a : m_model->annotations()) onAnnotationAdded(a.id);
    applyRegion();
    applyAxesInfo();
    replot();
}

// ---- view ----------------------------------------------------------------

ViewRange PlotRenderer::viewRange() const
{
    const QCPRange x = m_x->range();
    const QCPRange y = m_y->range();
    return {x.lower, x.upper, y.lower, y.upper};
}

void PlotRenderer::setViewRange(const ViewRange& rIn)
{
    // QCustomPlot ignores ranges beyond +-1e250 or narrower than 1e-250:
    // clamp to what it can show instead of keeping the old view.
    ViewRange r = rIn;
    auto fit = [](double& lo, double& hi) {
        if (!std::isfinite(lo) || !std::isfinite(hi)) return;
        const double big = QCPRange::maxRange * 0.25, small = QCPRange::minRange * 100;
        lo = std::clamp(lo, -big, big);
        hi = std::clamp(hi, -big, big);
        if (hi - lo < small) {
            const double c = 0.5 * (lo + hi);
            lo = c - small;
            hi = c + small;
        }
    };
    fit(r.xmin, r.xmax);
    fit(r.ymin, r.ymax);
    m_x->setRange(r.xmin, r.xmax);
    m_y->setRange(r.ymin, r.ymax);
    // keep the mirrored frame axes in sync (tick positions)
    m_x2->setRange(m_x->range());
    m_y2->setRange(m_y->range());
    replot();
}

void PlotRenderer::autoscale(bool doX, bool doY)
{
    double xmin, xmax, ymin, ymax;
    const bool xLog = m_model->axesInfo().xLog, yLog = m_model->axesInfo().yLog;
    if (!m_model->dataBounds(xmin, xmax, ymin, ymax, true, xLog, yLog)) {
        xmin = ymin = std::numeric_limits<double>::infinity();
        xmax = ymax = -xmin;
    }
    // Shared axes: the union with the panels linked to this one.
    auto unite = [&](const QList<PlotRenderer*>& partners, bool isX) {
        for (PlotRenderer* p : partners) {
            double a, b, c, d;
            if (!p->m_model->dataBounds(a, b, c, d, true, xLog, yLog)) continue;
            if (isX) xmin = std::min(xmin, a), xmax = std::max(xmax, b);
            else ymin = std::min(ymin, c), ymax = std::max(ymax, d);
        }
    };
    // A twin and its host share x too (the twin's x axis follows the host's).
    QList<PlotRenderer*> shareX = m_shareX;
    if (m_twin && !shareX.contains(m_twin)) shareX << m_twin;
    if (m_twinHost && !shareX.contains(m_twinHost)) shareX << m_twinHost;
    if (doX) unite(shareX, true);
    if (doY) unite(m_shareY, false);
    if (!(xmax >= xmin) || !(ymax >= ymin)) return;  // no data anywhere
    // A fitted axis follows the data from now on (the other keeps its state).
    if (doX) m_followX = true;
    if (doY) m_followY = true;
    // Partners linked to the fitted axes receive the range through the link:
    // that is a fit for them too, not a manual change.
    QList<PlotRenderer*> partners;
    if (doX) partners += shareX;
    if (doY) partners += m_shareY;
    for (PlotRenderer* p : partners) p->m_autoscaling = true;
    // ...and they follow their data again, like this panel.
    if (doX)
        for (PlotRenderer* p : shareX) p->m_followX = true;
    if (doY)
        for (PlotRenderer* p : m_shareY) p->m_followY = true;
    struct PartnerGuard {
        QList<PlotRenderer*>& list;
        ~PartnerGuard()
        {
            for (PlotRenderer* p : list) p->m_autoscaling = false;
        }
    } partnerGuard{partners};
    struct Guard {
        bool& flag;
        ~Guard() { flag = false; }
    } guard{m_autoscaling = true};
    // Padding in log space for logarithmic axes.
    auto pad = [](double& lo, double& hi, double fraction, bool log) {
        if (!log) return padRange(lo, hi, fraction);
        double a = std::log10(lo), b = std::log10(hi);
        padRange(a, b, fraction);
        lo = std::pow(10.0, a);
        hi = std::pow(10.0, b);
    };
    ViewRange r = viewRange();
    if (doX) {
        // Curves (spectra, time series) span x exactly; points drawn with
        // symbols or error bars get a small margin so the edge ones are whole.
        // Filled shapes without an outline (bars) get matplotlib's 5 % margin.
        bool points = false, shapes = false;
        for (const auto& d : m_model->datasets()) {
            if (!d.style.visible) continue;
            points |= d.style.scatter != ScatterShape::None || !d.xErrLow.isEmpty() || !d.yErrLow.isEmpty();
            shapes |= d.style.fillColor.isValid() && d.style.lineStyle == LineStyle::None && !d.x.isEmpty();
        }
        pad(xmin, xmax, shapes ? 0.05 : points ? 0.03 : 0.0, xLog);
        r.xmin = xmin;
        r.xmax = xmax;
    }
    if (doY) {
        // Curves get headroom; a pure 2D (contour) view is fitted exactly.
        // An image keeps the view tight (lines drawn over it add no margin).
        bool anyCurve = false, anyImage = false;
        for (const auto& d : m_model->datasets()) anyCurve |= d.style.visible && !d.x.isEmpty();
        for (const auto& m : m_model->matrices()) anyImage |= m.style.visible && m.style.showImage;
        pad(ymin, ymax, anyCurve && !anyImage ? 0.05 : 0.0, yLog);
        r.ymin = ymin;
        r.ymax = ymax;
    }
    setViewRange(r);
}

void PlotRenderer::setHomeView(const ViewRange& r)
{
    m_home = r;
    m_hasHome = true;
}

void PlotRenderer::resetView()
{
    if (m_hasHome) setViewRange(m_home);
    else autoscale();
}

void PlotRenderer::maybeCaptureHome()
{
    // New data: re-fit while the view still follows the data (nobody zoomed
    // or set limits), and remember the fitted view as "home".
    // Limits the user set before any data (set_xlim, then plot) are kept.
    if (!m_autoHome || (!m_followX && !m_followY && m_hasHome)) return;
    if (m_followX || m_followY) autoscale(m_followX, m_followY);
    captureHomeView();
}

// ---- coordinates -----------------------------------------------------------

QPointF PlotRenderer::pixelToData(const QPointF& px) const
{
    return {m_x->pixelToCoord(px.x()), m_y->pixelToCoord(px.y())};
}

QPointF PlotRenderer::dataToPixel(const QPointF& d) const
{
    return {m_x->coordToPixel(d.x()), m_y->coordToPixel(d.y())};
}

bool PlotRenderer::isInsidePlotArea(const QPointF& px) const
{
    return m_rect->rect().contains(px.toPoint());
}

// ---- hit testing -------------------------------------------------------------

ObjectRef PlotRenderer::hitTestObject(const QPointF& px, double tol) const
{
    // QCPItemText::selectTest reports a click *inside* the text box as
    // 0.99 * selectionTolerance, so text items use at least that tolerance.
    const double textTol = std::max(tol, double(m_plot->selectionTolerance()));
    // Annotations are drawn above markers, so test them first (last added on top).
    const auto& anns = m_model->annotations();
    for (auto it = anns.rbegin(); it != anns.rend(); ++it) {
        if (auto* item = m_annotations.value(it->id)) {
            const double d = item->selectTest(px, false);
            if (d >= 0 && d <= textTol) return {ObjectKind::Annotation, it->id};
        }
    }
    // Peaks (crosses and their labels) come next.
    if (m_peaks) {
        const PeakOverlay::Hit h = m_peaks->hitTest(px, tol);
        if (h.id != kInvalidId) return {ObjectKind::Peak, h.id};
    }
    if (!isInsidePlotArea(px)) return {};
    const auto& markers = m_model->markers();
    ObjectRef best;
    double bestDist = tol;
    for (auto it = markers.rbegin(); it != markers.rend(); ++it) {
        const MarkerVisual v = m_markers.value(it->id);
        if (!v.line) continue;
        double d;
        const bool vert = it->orientation == Orientation::Vertical;
        const double p = vert ? px.x() : px.y();
        const double a = vert ? m_x->coordToPixel(it->position) : m_y->coordToPixel(it->position);
        d = std::abs(p - a);
        if (it->span) {  // a band is grabbed at either edge (its inside stays free for zoom / pan)
            const double b = vert ? m_x->coordToPixel(it->spanEnd) : m_y->coordToPixel(it->spanEnd);
            d = std::min(d, std::abs(p - b));
        }
        if (v.label && v.label->visible()) {
            const double dl = v.label->selectTest(px, false);
            if (dl >= 0 && dl <= textTol) d = std::min(d, std::min(dl, tol));
        }
        if (d <= bestDist) {
            bestDist = d;
            best = {ObjectKind::Marker, it->id};
        }
    }
    return best;
}

RegionHit PlotRenderer::hitTestRegion(const QPointF& px, double tol) const
{
    const Region& r = m_model->region();
    if (!r.active || !isInsidePlotArea(px)) return RegionHit::None;
    const double p0 = m_x->coordToPixel(r.xmin);
    const double p1 = m_x->coordToPixel(r.xmax);
    const double lo = std::min(p0, p1), hi = std::max(p0, p1);
    // Edge nearest to the cursor wins (matters when the region is narrow).
    const double d0 = std::abs(px.x() - p0), d1 = std::abs(px.x() - p1);
    if (std::min(d0, d1) <= tol) return d0 <= d1 ? RegionHit::MinEdge : RegionHit::MaxEdge;
    if (px.x() > lo && px.x() < hi) return RegionHit::Inside;
    return RegionHit::None;
}

void PlotRenderer::setHighlight(const ObjectRef& ref)
{
    if (ref == m_highlight) return;
    const ObjectRef old = m_highlight;
    m_highlight = ref;
    for (const ObjectRef& r : {old, ref}) {
        if (r.kind == ObjectKind::Marker) applyMarker(r.id);
        else if (r.kind == ObjectKind::Annotation) applyAnnotation(r.id);
    }
    m_peaks->setHighlight(ref.kind == ObjectKind::Peak ? ref.id : kInvalidId);
    replotObjectLayers();
}

Style PlotRenderer::displayStyle() const
{
    Style s = m_model->style();
    if (DisplayTheme::instance()->plotOverlayActive(m_exportMode)) DisplayTheme::instance()->applyTo(s);
    return s;
}

QColor PlotRenderer::ink(const QColor& c) const
{
    return DisplayTheme::instance()->plotOverlayActive(m_exportMode) ? DisplayTheme::instance()->ink(c) : c;
}

QColor PlotRenderer::labelBox(const Style& st)
{
    QColor c = st.axesFace;  // white on light styles, the theme's plot background on dark ones
    c.setAlpha(225);
    return c;
}

void PlotRenderer::refreshAppearance()
{
    applyStyle();  // also markers, annotations, axes labels, peaks
    for (const Dataset& d : m_model->datasets()) {
        applyDatasetAppearance(d.id);
        updateErrorBars(d.id);
    }
    for (const Matrix& m : m_model->matrices()) applyMatrixAppearance(m.id);
    applyRegion();
    replot();
}

void PlotRenderer::setExportMode(bool on)
{
    const bool themeChanges = DisplayTheme::instance()->plotOverlayActive(m_exportMode) !=
                              DisplayTheme::instance()->plotOverlayActive(on);
    m_exportMode = on;
    applyRegion();
    if (themeChanges) {  // exports use the figure's own colours (see DisplayTheme)
        refreshAppearance();
        if (m_plot) m_plot->replot(QCustomPlot::rpImmediateRefresh);
    }
    m_peaks->setExportMode(on);
    if (m_highlight.kind == ObjectKind::Marker) applyMarker(m_highlight.id);
    else if (m_highlight.kind == ObjectKind::Annotation) applyAnnotation(m_highlight.id);
}

void PlotRenderer::replot()
{
    if (m_plot) m_plot->replot(QCustomPlot::rpQueuedReplot);
}

void PlotRenderer::replotObjectLayers()
{
    if (!m_plot) return;
    m_regionLayer->replot();
    m_objectLayer->replot();
}

// ---- datasets ------------------------------------------------------------------

void PlotRenderer::onDatasetAdded(ObjectId id)
{
    const Dataset* d = m_model->dataset(id);
    if (!d || m_plottables.contains(id)) return;
    applyDatasetData(id);  // creates the plottable
    applyDatasetAppearance(id);
    for (const auto& o : m_model->datasets())  // bands filled towards this dataset
        if (o.style.fillTo == id) applyDatasetAppearance(o.id);
    syncLegend();
    maybeCaptureHome();
    replot();
}

void PlotRenderer::startFresh()
{
    // A cleared panel (Figure.clear / cla / clf) fits its next data as a new
    // one would. Panels that keep their x window (timeline rows) refit y only.
    if (m_autoHome) {
        m_followX = true;
        m_hasHome = false;
    }
    m_followY = true;
}

void PlotRenderer::onDatasetRemoved(ObjectId id)
{
    removeErrorBars(id);
    if (auto* p = m_plottables.take(id)) m_plot->removePlottable(p);
    // Bands that were filled towards this dataset lose their partner.
    for (const auto& d : m_model->datasets())
        if (d.style.fillTo == id) applyDatasetAppearance(d.id);
    syncLegend();
    replot();
}

void PlotRenderer::applyDatasetData(ObjectId id)
{
    const Dataset* d = m_model->dataset(id);
    if (!d) return;
    // QCPGraph requires monotonically increasing x (it sorts by key and uses
    // adaptive sampling, which keeps very large data sets fast). Data that is
    // not sorted in x - e.g. a parametric curve, or a spectrum stored from
    // high to low ppm - uses a QCPCurve, which keeps the point order; its
    // line is decimated per pixel column on screen (DecimatedCurve).
    const bool sorted = isSorted(d->x);
    QCPAbstractPlottable* p = m_plottables.value(id);
    const bool needGraph = sorted;
    if (p && (qobject_cast<QCPGraph*>(p) != nullptr) != needGraph) {
        removeErrorBars(id);  // attached to the old plottable
        m_plot->removePlottable(p);
        p = nullptr;
    }
    if (!p) {
        if (needGraph) p = new QCPGraph(m_x, m_y);
        else p = new DecimatedCurve(m_x, m_y);  // drawn decimated on screen, in full in exports
        p->setSelectable(QCP::stNone);
        m_plottables.insert(id, p);
        applyDatasetAppearance(id);
        // Bands filled towards this dataset point at the old plottable: relink.
        for (const auto& o : m_model->datasets())
            if (o.style.fillTo == id) applyDatasetAppearance(o.id);
        syncLegend();
    }
    if (auto* g = qobject_cast<QCPGraph*>(p)) g->setData(d->x, d->y, true);
    else if (auto* c = qobject_cast<QCPCurve*>(p)) c->setData(d->x, d->y);
    if (d->style.fillColor.isValid() && qobject_cast<QCPCurve*>(p)) applyDatasetAppearance(id);  // fillable?
    updateErrorBars(id);
}

void PlotRenderer::removeErrorBars(ObjectId id)
{
    const ErrorVisual e = m_errorBars.take(id);
    if (e.y) m_plot->removePlottable(e.y);
    if (e.x) m_plot->removePlottable(e.x);
}

void PlotRenderer::updateErrorBars(ObjectId id)
{
    const Dataset* d = m_model->dataset(id);
    auto* target = dynamic_cast<QCPPlottableInterface1D*>(m_plottables.value(id));
    if (!d || !target) return;
    ErrorVisual& e = m_errorBars[id];
    const Style st = displayStyle();
    auto make = [&](QCPErrorBars*& bars, const QVector<double>& lo, const QVector<double>& hi,
                    QCPErrorBars::ErrorType type) {
        if (lo.isEmpty() && hi.isEmpty()) {
            if (bars) m_plot->removePlottable(bars);
            bars = nullptr;
            return;
        }
        if (!bars) {
            bars = new QCPErrorBars(m_x, m_y);
            bars->setSelectable(QCP::stNone);
            bars->removeFromLegend();
        }
        bars->setErrorType(type);
        bars->setDataPlottable(m_plottables.value(id));
        const QVector<double>& l = lo.isEmpty() ? hi : lo;
        const QVector<double>& h = hi.isEmpty() ? lo : hi;
        bars->setData(l, h);
        QPen pen(ink(d->style.color), std::max(1.0, d->style.lineWidth * 0.8));
        pen.setCapStyle(Qt::FlatCap);
        bars->setPen(pen);
        bars->setWhiskerWidth(st.errorbarCapSize * 2);
        bars->setSymbolGap(d->style.scatter != ScatterShape::None ? d->style.scatterSize : 0);
        bars->setVisible(d->style.visible);
    };
    // Error arrays are in data order: QCPGraph only receives already sorted x
    // (setData(..., alreadySorted = true)) and QCPCurve keeps the order.
    make(e.y, d->yErrLow, d->yErrHigh, QCPErrorBars::etValueError);
    make(e.x, d->xErrLow, d->xErrHigh, QCPErrorBars::etKeyError);
    if (!e.x && !e.y) m_errorBars.remove(id);
}

void PlotRenderer::applyDatasetAppearance(ObjectId id)
{
    const Dataset* d = m_model->dataset(id);
    QCPAbstractPlottable* p = m_plottables.value(id);
    if (!d || !p) return;
    const DatasetStyle& s = d->style;
    // e.g. black lines stay visible on dark themes; colour-mapped points keep
    // their exact colours (they must match the colour scale).
    const QColor color = s.exactColor ? s.color : ink(s.color);
    QPen pen(color, s.lineWidth, toPenStyle(s.lineStyle), Qt::RoundCap, Qt::RoundJoin);
    p->setPen(pen);
    p->setName(d->name);
    p->setVisible(s.visible);
    p->setLayer(s.fillColor.isValid() ? QStringLiteral("fills") : QStringLiteral("main"));
    // Filled symbols (open symbols like x/+ ignore the brush).
    const QColor edge = s.markerEdge.isValid() ? ink(s.markerEdge) : color;
    QPen edgePen(edge.alpha() == 0 ? QColor(Qt::transparent) : edge, 1.0);
    edgePen.setCosmetic(true);  // custom symbol paths are drawn scaled; the outline stays 1 px
    edgePen.setJoinStyle(Qt::RoundJoin);
    const QColor face = s.markerFace.isValid() ? ink(s.markerFace) : color;
    const QBrush faceBrush = face.alpha() == 0 ? QBrush(Qt::NoBrush) : QBrush(face);
    const QCPScatterStyle scatter = makeScatterStyle(s.scatter, edgePen, faceBrush, s.scatterSize);
    // A QCPCurve (unsorted x) with NaN / inf points must not be filled: Qt's
    // polygon filler never finishes on such paths (the line is still drawn).
    bool fillable = true;
    if (qobject_cast<QCPCurve*>(p))
        for (qsizetype i = 0; i < d->x.size() && fillable; ++i)
            fillable = std::isfinite(d->x[i]) && std::isfinite(d->y[i]);
    p->setBrush(s.fillColor.isValid() && fillable ? QBrush(s.fillColor) : QBrush(Qt::NoBrush));
    if (auto* g = qobject_cast<QCPGraph*>(p)) {
        QCPGraph::LineStyle ls = QCPGraph::lsLine;
        // QCustomPlot names: lsStepLeft = point on the left of its step (= "post").
        switch (s.step) {
        case StepMode::None: ls = QCPGraph::lsLine; break;
        case StepMode::Post: ls = QCPGraph::lsStepLeft; break;
        case StepMode::Pre: ls = QCPGraph::lsStepRight; break;
        case StepMode::Mid: ls = QCPGraph::lsStepCenter; break;
        }
        // "No line" keeps the line geometry (needed for fills and as a band
        // partner) but draws it with an invisible pen.
        if (s.lineStyle == LineStyle::None) p->setPen(Qt::NoPen);
        g->setLineStyle(ls);
        g->setScatterStyle(scatter);
        QCPGraph* partner = qobject_cast<QCPGraph*>(m_plottables.value(s.fillTo));
        g->setChannelFillGraph(s.fillColor.isValid() && partner != g ? partner : nullptr);
    } else if (auto* c = qobject_cast<QCPCurve*>(p)) {
        c->setLineStyle(s.lineStyle == LineStyle::None ? QCPCurve::lsNone : QCPCurve::lsLine);
        c->setScatterStyle(scatter);
    }
    if (m_errorBars.contains(id)) updateErrorBars(id);
}

void PlotRenderer::syncLegend()
{
    // Legend order follows dataset order in the model; hidden or unnamed
    // datasets are omitted.
    m_legend->clearItems();
    for (const auto& d : m_model->datasets()) {
        QCPAbstractPlottable* p = m_plottables.value(d.id);
        if (p && d.style.visible && d.style.inLegend && !d.name.isEmpty())
            m_legend->addItem(new RichLegendItem(m_legend, p, m_model->style().mathText));
    }
    // Labelled reference lines / bands (axvline / axvspan with a label).
    for (const auto& mk : m_model->markers())
        if (QCPGraph* g = m_markers.value(mk.id).legendSample)
            m_legend->addItem(new RichLegendItem(m_legend, g, m_model->style().mathText));
    // twinx: the host's legend can list the twin's lines too (one legend).
    if (m_twin && m_model->axesInfo().legendWithTwin) {
        for (const auto& d : m_twin->m_model->datasets()) {
            QCPAbstractPlottable* p = m_twin->m_plottables.value(d.id);
            if (p && d.style.visible && d.style.inLegend && !d.name.isEmpty())
                m_legend->addItem(new RichLegendItem(m_legend, p, m_model->style().mathText));
        }
        for (const auto& mk : m_twin->m_model->markers())
            if (QCPGraph* g = m_twin->m_markers.value(mk.id).legendSample)
                m_legend->addItem(new RichLegendItem(m_legend, g, m_model->style().mathText));
    }
    for (const auto& m : m_model->matrices()) {
        const MatrixVisual v = m_matrices.value(m.id);
        // Images without contours have no legend entry (as in matplotlib); the
        // colour bar carries their name.
        if (v.contour && m.style.visible && m.style.showContours && m.style.labelled && !m.name.isEmpty())
            m_legend->addItem(new RichLegendItem(m_legend, v.contour, m_model->style().mathText));
    }
    // A twin whose lines the host lists shows no legend of its own (no duplicates).
    const bool listedByHost = m_twinHost && m_twinHost->m_model->axesInfo().legendWithTwin;
    m_legendWanted = m_model->axesInfo().legendVisible && m_legend->itemCount() > 0 && !listedByHost;
    m_legend->setVisible(m_legendWanted && legendFits());
    // The host lists this panel's lines: keep it current.
    if (m_twinHost && m_twinHost->m_model->axesInfo().legendWithTwin) m_twinHost->syncLegend();
}

// ---- 2D data ---------------------------------------------------------------------------

ContourPlottable* PlotRenderer::contourPlottable(ObjectId id) const
{
    return m_matrices.value(id).contour;
}

const Matrix* PlotRenderer::matrixAt(const QPointF& d) const
{
    const auto& ms = m_model->matrices();
    for (auto it = ms.rbegin(); it != ms.rend(); ++it) {
        if (!it->style.visible) continue;
        if (d.x() >= std::min(it->x0, it->x1) && d.x() <= std::max(it->x0, it->x1) &&
            d.y() >= std::min(it->y0, it->y1) && d.y() <= std::max(it->y0, it->y1))
            return &*it;
    }
    return nullptr;
}

QList<ObjectId> PlotRenderer::levelTargets() const
{
    if (m_highlight.kind == ObjectKind::Matrix && m_model->matrix(m_highlight.id))
        return {m_highlight.id};
    QList<ObjectId> ids;
    for (const auto& m : m_model->matrices())
        if (m.style.visible) ids.push_back(m.id);
    return ids;
}

void PlotRenderer::onMatrixAdded(ObjectId id)
{
    if (!m_model->matrix(id) || m_matrices.contains(id)) return;
    MatrixVisual v;
    v.contour = new ContourPlottable(m_x, m_y);
    m_matrices.insert(id, v);
    applyMatrixData(id);
    applyMatrixAppearance(id);
    syncLegend();
    maybeCaptureHome();
    replot();
}

void PlotRenderer::onMatrixRemoved(ObjectId id)
{
    const MatrixVisual v = m_matrices.take(id);
    if (v.contour) m_plot->removePlottable(v.contour);
    if (v.image) m_plot->removePlottable(v.image);
    if (m_highlight.kind == ObjectKind::Matrix && m_highlight.id == id) m_highlight = {};
    syncLegend();
    updateColorBar();  // the removed image may have had the colour bar
    replot();
}

void PlotRenderer::applyMatrixData(ObjectId id)
{
    const Matrix* m = m_model->matrix(id);
    const MatrixVisual v = m_matrices.value(id);
    if (!m || !v.contour) return;
    v.contour->setMatrix(*m);
    updateMatrixImage(id);
}

void PlotRenderer::applyMatrixAppearance(ObjectId id)
{
    const Matrix* m = m_model->matrix(id);
    const MatrixVisual v = m_matrices.value(id);
    if (!m || !v.contour) return;
    ContourStyle cs = m->style;
    if (!cs.showImage) {  // over the (light) colour-map image the original colours read best
        cs.positiveColor = ink(cs.positiveColor);  // dark contours stay visible on dark themes
        cs.negativeColor = ink(cs.negativeColor);
    }
    v.contour->setContourStyle(cs);  // recomputes only if the levels changed
    v.contour->setName(m->name);
    v.contour->setVisible(m->style.visible && m->style.showContours);
    // The colour map's cells only have to be rebuilt when it is switched on
    // (the data path rebuilds them too); level scrolling must not redo nx*ny
    // cells. Colours and limits are cheap.
    if (m->style.showImage != (v.image != nullptr) || (v.image && m->style.filled != v.refined))
        updateMatrixImage(id);
    else if (v.image) applyImageAppearance(*m, m_matrices[id]);
    updateColorBar();
    syncLegend();  // contours on/off, name
}

void PlotRenderer::applyImageAppearance(const Matrix& m, MatrixVisual& v)
{
    if (!v.image) return;
    const ContourStyle& s = m.style;
    const bool signedData = v.lo < 0 && v.hi > 0;
    QCPColorGradient g;
    colormapGradient(s.colormap, signedData, &g);
    QCPRange range;
    if (s.fixedRange) {
        // A missing limit (stored as -inf / +inf) comes from the data.
        const double lo = std::isfinite(s.vmin) ? s.vmin : v.lo;
        const double hi = std::isfinite(s.vmax) ? s.vmax : v.hi;
        range = QCPRange(lo, hi > lo ? hi : lo + 1);
    } else if (colormapIsDiverging(s.colormap, signedData)) {
        const double a = std::max({std::abs(v.lo), std::abs(v.hi), 1e-300});
        range = QCPRange(-a, a);  // zero sits in the middle of the map
    } else {
        range = QCPRange(v.lo, v.hi > v.lo ? v.hi : v.lo + 1);
    }
    if (s.filled) {
        // contourf: one flat colour per band between consecutive levels.
        std::vector<double> lv = contourLevels(s);
        std::sort(lv.begin(), lv.end());
        lv.erase(std::unique(lv.begin(), lv.end()), lv.end());
        // Levels that do not span the data (e.g. geometric NMR levels, or
        // negative ones on positive data): bands between the levels inside the
        // data range plus one below the lowest and one above the highest, so
        // every level line is a band edge.
        const double tol = 1e-9 * (v.hi - v.lo);  // rounding in level values (e.g. -3.4000000000000004)
        if (!lv.empty() && v.hi > v.lo && (lv.front() > v.lo + tol || lv.back() < v.hi - tol)) {
            std::vector<double> inside{v.lo};
            for (double l : lv)
                if (l > v.lo && l < v.hi) inside.push_back(l);
            inside.push_back(v.hi);
            lv = inside;
        }
        if (lv.size() >= 2) {
            const double lo = lv.front(), hi = lv.back();
            const int bands = int(lv.size()) - 1;
            QCPColorGradient banded;
            banded.clearColorStops();
            banded.setLevelCount(1000);
            for (int i = 0; i < bands; ++i) {
                // The colour at the band's middle value, as matplotlib.
                // Colours on the image's colour scale (centred on zero for a
                // diverging map, or vmin..vmax), at the band's middle value.
                const QColor c = g.color(0.5 * (lv[i] + lv[i + 1]), range);
                const double p0 = (lv[i] - lo) / (hi - lo), p1 = (lv[i + 1] - lo) / (hi - lo);
                banded.setColorStopAt(p0, c);
                banded.setColorStopAt(std::max(p0, p1 - 1e-4), c);
            }
            g = banded;
            range = QCPRange(lo, hi);
        }
    }
    g.setNanHandling(QCPColorGradient::nhTransparent);  // NaN cells are gaps
    v.image->setGradient(g);
    v.image->setDataRange(range);
    v.image->setInterpolate(s.smooth);
    v.image->setVisible(s.visible);
}

void PlotRenderer::updateColorBar()
{
    // One colour bar per panel: for the first visible image that asks for one.
    const Matrix* shown = nullptr;
    for (const Matrix& m : m_model->matrices())
        if (m.style.visible && m.style.showImage && m.style.colorBar && m_matrices.value(m.id).image) {
            shown = &m;
            break;
        }
    if (!shown) {
        if (m_colorBar && m_colorBar->visible()) m_colorBar->setVisible(false);
        m_colorBarWidth = 0;
        updateRightPadding();
        return;
    }
    if (!m_colorBar) {
        m_colorBar = new ColorBar(m_plot, m_rect);
        m_colorBar->setLayer(m_objectLayer);
    }
    const Style st = displayStyle();
    const QCPColorMap* img = m_matrices.value(shown->id).image;
    m_colorBar->set(img->gradient(), img->dataRange(), shown->style.labelled ? shown->name : QString(), font(st.ytick.labelSize), st.axesEdge,
                    st.ytick.labelColor, st.mathText);
    m_colorBar->setVisible(m_panelVisible);
    m_colorBarWidth = m_colorBar->requiredWidth();  // room in the right margin
    updateRightPadding();
}

void PlotRenderer::updateMatrixImage(ObjectId id)
{
    const Matrix* m = m_model->matrix(id);
    MatrixVisual& v = m_matrices[id];
    const bool want = m && m->style.showImage && m->nx > 0 && m->ny > 0;
    if (!want) {
        if (v.image) m_plot->removePlottable(v.image);
        v.image = nullptr;
        return;
    }
    if (!v.image) {
        v.image = new QCPColorMap(m_x, m_y);
        v.image->setLayer(m_imageLayer);
        v.image->setSelectable(QCP::stNone);
        v.image->setInterpolate(true);
        v.image->setTightBoundary(false);
    }
    // Filled contours: bands are drawn from the colour of each image cell, so
    // the cells are made finer (bilinear interpolation) for smooth band edges.
    const int maxN = std::max(m->nx, m->ny);
    const int f = m->style.filled && m->nx > 1 && m->ny > 1 ? std::clamp(600 / std::max(1, maxN), 1, 8) : 1;
    const int nx = (m->nx - 1) * f + 1, ny = (m->ny - 1) * f + 1;
    v.refined = m->style.filled;
    const bool flipX = m->x0 > m->x1, flipY = m->y0 > m->y1;
    auto* data = new QCPColorMapData(nx, ny, QCPRange(m->x0, m->x1), QCPRange(m->y0, m->y1));
    double lo = std::numeric_limits<double>::infinity(), hi = -lo;
    auto at = [m](int ix, int iy) { return m->z[qsizetype(iy) * m->nx + ix]; };
    for (int iy = 0; iy < ny; ++iy)
        for (int ix = 0; ix < nx; ++ix) {
            double z;
            if (f == 1) {
                z = at(ix, iy);
            } else {
                const int x0 = std::min(ix / f, m->nx - 2), y0 = std::min(iy / f, m->ny - 2);
                const double tx = double(ix - x0 * f) / f, ty = double(iy - y0 * f) / f;
                z = (1 - ty) * ((1 - tx) * at(x0, y0) + tx * at(x0 + 1, y0)) +
                    ty * ((1 - tx) * at(x0, y0 + 1) + tx * at(x0 + 1, y0 + 1));
            }
            // QCPColorMapData keeps its ranges ascending: a grid given with
            // descending coordinates (ppm, x = 10..0) is stored mirrored.
            data->setCell(flipX ? nx - 1 - ix : ix, flipY ? ny - 1 - iy : iy, z);
            if (std::isfinite(z)) lo = std::min(lo, z), hi = std::max(hi, z);
        }
    if (!(hi >= lo)) lo = hi = 0;  // no finite value
    v.lo = lo;
    v.hi = hi;
    v.image->setData(data, false);
    applyImageAppearance(*m, v);
    updateColorBar();
}

// ---- markers -------------------------------------------------------------------------

void PlotRenderer::onMarkerAdded(ObjectId id)
{
    if (m_markers.contains(id)) return;
    MarkerVisual v;
    v.line = new QCPItemStraightLine(m_plot);
    bindItem(v.line);
    v.line->setLayer(m_objectLayer);
    v.line->setSelectable(false);
    v.label = new RichTextItem(m_plot);
    bindItem(v.label);
    v.label->setLayer(m_objectLayer);
    v.label->setSelectable(false);
    v.label->setPadding(QMargins(4, 2, 4, 2));
    v.label->setBrush(QColor(255, 255, 255, 225));
    v.label->setClipToAxisRect(true);
    m_markers.insert(id, v);
    applyMarker(id);
    replotObjectLayers();
}

void PlotRenderer::onMarkerRemoved(ObjectId id)
{
    const MarkerVisual v = m_markers.take(id);
    if (v.line) m_plot->removeItem(v.line);
    if (v.label) m_plot->removeItem(v.label);
    if (v.band) m_plot->removeItem(v.band);
    if (v.legendSample) {
        m_plot->removePlottable(v.legendSample);
        syncLegend();
    }
    if (m_highlight.kind == ObjectKind::Marker && m_highlight.id == id) m_highlight = {};
    replotObjectLayers();
}

void PlotRenderer::applyMarker(ObjectId id)
{
    const Marker* m = m_model->marker(id);
    const MarkerVisual v = m_markers.value(id);
    if (!m || !v.line) return;
    const bool hl = !m_exportMode && m_highlight == ObjectRef{ObjectKind::Marker, id};

    QPen pen(ink(m->color), m->lineWidth + (hl ? 1.0 : 0.0), toPenStyle(m->lineStyle));
    if (m->lineStyle == LineStyle::None) pen.setStyle(Qt::SolidLine);
    v.line->setPen(pen);

    if (m->orientation == Orientation::Vertical) {
        v.line->point1->setTypeX(QCPItemPosition::ptPlotCoords);
        v.line->point1->setTypeY(QCPItemPosition::ptAxisRectRatio);
        v.line->point2->setTypeX(QCPItemPosition::ptPlotCoords);
        v.line->point2->setTypeY(QCPItemPosition::ptAxisRectRatio);
        v.line->point1->setCoords(m->position, 0.0);
        v.line->point2->setCoords(m->position, 1.0);
        // Label hangs from the top of the plot area, just right of the line.
        v.label->position->setTypeX(QCPItemPosition::ptPlotCoords);
        v.label->position->setTypeY(QCPItemPosition::ptAxisRectRatio);
        v.label->position->setCoords(m->position, 0.008);
        v.label->setPositionAlignment(Qt::AlignTop | Qt::AlignLeft);
        v.label->setPadding(QMargins(4, 2, 4, 2));
    } else {
        v.line->point1->setTypeX(QCPItemPosition::ptAxisRectRatio);
        v.line->point1->setTypeY(QCPItemPosition::ptPlotCoords);
        v.line->point2->setTypeX(QCPItemPosition::ptAxisRectRatio);
        v.line->point2->setTypeY(QCPItemPosition::ptPlotCoords);
        v.line->point1->setCoords(0.0, m->position);
        v.line->point2->setCoords(1.0, m->position);
        v.label->position->setTypeX(QCPItemPosition::ptAxisRectRatio);
        v.label->position->setTypeY(QCPItemPosition::ptPlotCoords);
        v.label->position->setCoords(0.006, m->position);
        v.label->setPositionAlignment(Qt::AlignBottom | Qt::AlignLeft);
    }

    QString text = m->inLegend ? QString() : m->label;
    if (m->showValue) {
        const QString value = (m->orientation == Orientation::Vertical ? "x = " : "y = ") +
                              fmt(m->position);
        text = text.isEmpty() ? value : text + "\n" + value;
    }
    const Style st = displayStyle();
    v.label->setText(text, font(st.xtick.labelSize), st.mathText);
    v.label->setColor(st.labelColor);
    v.label->setVisible(!text.isEmpty() && m_panelVisible);
    v.line->setVisible(m_panelVisible && !m->span);
    QPen border(ink(m->color), hl ? 1.5 : 1.0);
    v.label->setPen(border);
    v.label->setBrush(labelBox(st));
    // A span: a band across the whole panel (always full height / width,
    // whatever the view; not data, so it never affects autoscaling).
    MarkerVisual& mv = m_markers[id];
    if (m->span && !mv.band) {
        mv.band = new QCPItemRect(m_plot);
        bindItem(mv.band);
        mv.band->setLayer(m_regionLayer);  // under the curves
        mv.band->setSelectable(false);
    } else if (!m->span && mv.band) {
        m_plot->removeItem(mv.band);
        mv.band = nullptr;
    }
    if (mv.band) {
        const bool vertical = m->orientation == Orientation::Vertical;
        for (QCPItemPosition* p : {mv.band->topLeft, mv.band->bottomRight}) {
            p->setTypeX(vertical ? QCPItemPosition::ptPlotCoords : QCPItemPosition::ptAxisRectRatio);
            p->setTypeY(vertical ? QCPItemPosition::ptAxisRectRatio : QCPItemPosition::ptPlotCoords);
        }
        if (vertical) {
            mv.band->topLeft->setCoords(m->position, 0.0);
            mv.band->bottomRight->setCoords(m->spanEnd, 1.0);
        } else {
            mv.band->topLeft->setCoords(0.0, m->position);
            mv.band->bottomRight->setCoords(1.0, m->spanEnd);
        }
        QColor fill = ink(m->color);
        if (fill.alpha() == 255) fill.setAlphaF(0.25);
        mv.band->setBrush(fill);
        mv.band->setPen(hl ? QPen(kHighlight, 1, Qt::DashLine) : QPen(Qt::NoPen));
        mv.band->setVisible(m_panelVisible);
    }
    // Legend entry: an empty graph (renderer-only, never data) with the look.
    const bool wantSample = m->inLegend && !m->label.isEmpty();
    if (wantSample && !mv.legendSample) {
        mv.legendSample = new QCPGraph(m_x, m_y);
        mv.legendSample->setSelectable(QCP::stNone);
        mv.legendSample->removeFromLegend();
    } else if (!wantSample && mv.legendSample) {
        m_plot->removePlottable(mv.legendSample);
        mv.legendSample = nullptr;
    }
    if (mv.legendSample) {
        mv.legendSample->setName(m->label);
        if (m->span) {
            QColor fill = ink(m->color);
            if (fill.alpha() == 255) fill.setAlphaF(0.25);
            mv.legendSample->setPen(QPen(fill, 6));  // a thick swatch of the band colour
        } else {
            QPen p(ink(m->color), m->lineWidth, toPenStyle(m->lineStyle));
            if (m->lineStyle == LineStyle::None) p.setStyle(Qt::SolidLine);
            mv.legendSample->setPen(p);
        }
    }
    syncLegend();
}

// ---- annotations -------------------------------------------------------------------------

void PlotRenderer::onAnnotationAdded(ObjectId id)
{
    if (m_annotations.contains(id)) return;
    auto* t = new RichTextItem(m_plot);
    bindItem(t);
    t->setLayer(m_objectLayer);
    t->setSelectable(false);
    t->position->setType(QCPItemPosition::ptPlotCoords);
    t->setPositionAlignment(Qt::AlignLeft | Qt::AlignBottom);
    t->setPadding(QMargins(3, 2, 3, 2));
    m_annotations.insert(id, t);
    applyAnnotation(id);
    replotObjectLayers();
}

void PlotRenderer::onAnnotationRemoved(ObjectId id)
{
    if (auto* t = m_annotations.take(id)) m_plot->removeItem(t);
    if (auto* arrow = m_annotationArrows.take(id)) m_plot->removeItem(arrow);
    if (m_highlight.kind == ObjectKind::Annotation && m_highlight.id == id) m_highlight = {};
    replotObjectLayers();
}

void PlotRenderer::applyAnnotation(ObjectId id)
{
    const Annotation* a = m_model->annotation(id);
    RichTextItem* t = m_annotations.value(id);
    if (!a || !t) return;
    const Style st = displayStyle();
    const bool hl = !m_exportMode && m_highlight == ObjectRef{ObjectKind::Annotation, id};
    const auto anchorType = a->axesCoords ? QCPItemPosition::ptAxisRectRatio : QCPItemPosition::ptPlotCoords;
    const double anchorY = a->axesCoords ? 1.0 - a->y : a->y;  // the ratio counts from the top
    t->position->setType(anchorType);
    t->position->setCoords(a->x, anchorY);
    // Text is never cut at the frame (as matplotlib): a label may sit beside
    // or above the data. It is hidden instead when the point it is about
    // (the arrow target, else its anchor) leaves the view: annotationVisibility().
    t->setClipToAxisRect(false);
    // Unset size/colour follow the style (annotation.size / annotation.color).
    t->setText(a->text.isEmpty() ? QStringLiteral(" ") : a->text,
               font(a->fontSize > 0 ? a->fontSize : st.annotationSize), st.mathText);
    const QColor color = a->color.isValid() ? ink(a->color) : st.annotationColor;
    t->setColor(color);
    t->setPositionAlignment(Qt::Alignment(a->alignment));
    // Arrow from the text anchor to the annotated point.
    QCPItemLine* arrow = m_annotationArrows.value(id);
    if (a->arrow && !arrow) {
        arrow = new TextArrow(m_plot, t);
        bindItem(arrow);
        arrow->setLayer(m_objectLayer);
        arrow->setSelectable(false);
        arrow->setHead(QCPLineEnding(QCPLineEnding::esSpikeArrow, 8, 10));
        m_annotationArrows.insert(id, arrow);
    } else if (!a->arrow && arrow) {
        m_plot->removeItem(arrow);
        m_annotationArrows.remove(id);
        arrow = nullptr;
    }
    if (arrow) {
        arrow->start->setType(anchorType);
        arrow->start->setCoords(a->x, anchorY);
        arrow->end->setCoords(a->arrowX, a->arrowY);
        QPen pen(color, 1.2);
        pen.setCosmetic(true);
        arrow->setPen(pen);
        arrow->setClipToAxisRect(false);
    }
    t->setPen(hl ? QPen(kHighlight, 1, Qt::DashLine) : QPen(Qt::NoPen));
    updateAnnotationVisibility();
}

void PlotRenderer::finishLegend()
{
    const bool show = m_legendWanted && legendFits();
    if (m_legend->visible() != show) m_legend->setVisible(show);
    if (m_legendBest && show) placeLegendBest();
}

bool PlotRenderer::legendFits() const
{
    if (!m_compact) return true;  // a legend that was asked for stays on ordinary panels
    if (m_rect->outerRect().height() <= 0) return true;  // not laid out yet
    // Room for the legend plus its inset margins above and below (a frame
    // squeezed below zero height has none).
    return m_legend->minimumOuterSizeHint().height() + 20 <= m_rect->rect().height();
}

void PlotRenderer::updateAnnotationVisibility()
{
    for (auto it = m_annotations.begin(); it != m_annotations.end(); ++it) {
        const Annotation* a = m_model->annotation(it.key());
        if (!a) continue;
        bool show = m_panelVisible;
        // The arrow target is in data coordinates even for axes-placed text.
        if (show && (a->arrow || !a->axesCoords)) {
            const double px = a->arrow ? a->arrowX : a->x, py = a->arrow ? a->arrowY : a->y;
            show = m_x->range().contains(px) && m_y->range().contains(py);
        }
        it.value()->setVisible(show);
        if (QCPItemLine* arrow = m_annotationArrows.value(it.key())) arrow->setVisible(show);
    }
}

// ---- region / axes ---------------------------------------------------------------------------

void PlotRenderer::applyRegion()
{
    const Region& r = m_model->region();
    // The selection is an interactive aid: not part of exported figures
    // (except where it carries meaning, e.g. the timeline's navigator window).
    const bool on = r.active && m_panelVisible && (!m_exportMode || m_regionInExports);
    m_region.rect->setVisible(on);
    m_region.minEdge->setVisible(on);
    m_region.maxEdge->setVisible(on);
    m_region.label->setVisible(on && m_regionLabelOn);
    if (!on) return;
    m_region.rect->topLeft->setCoords(r.xmin, 0.0);
    m_region.rect->bottomRight->setCoords(r.xmax, 1.0);
    m_region.minEdge->point1->setCoords(r.xmin, 0.0);
    m_region.minEdge->point2->setCoords(r.xmin, 1.0);
    m_region.maxEdge->point1->setCoords(r.xmax, 0.0);
    m_region.maxEdge->point2->setCoords(r.xmax, 1.0);
    m_region.label->position->setCoords(0.5 * (r.xmin + r.xmax), 0.992);
    m_region.label->setText(QString("%1 – %2   (Δ %3)")
                                .arg(fmt(r.xmin), fmt(r.xmax), fmt(r.xmax - r.xmin)));
}

QFont PlotRenderer::font(double pointSize, bool bold) const
{
    const Style st = displayStyle();
    QFont f = m_plot->font();
    QStringList families;
    for (const QString& part : st.fontFamily.split(',', Qt::SkipEmptyParts)) {
        const QString name = part.trimmed();
        if (name == "sans-serif") f.setStyleHint(QFont::SansSerif);
        else if (name == "serif") f.setStyleHint(QFont::Serif);
        else if (name == "monospace") f.setStyleHint(QFont::Monospace);
        else families << name;
    }
    if (!families.isEmpty()) f.setFamilies(families);
    f.setPointSizeF(std::max(1.0, pointSize));
    f.setBold(bold);
    return f;
}

void PlotRenderer::applyStyle()
{
    const Style st = displayStyle();
    QCustomPlot* p = m_plot;
    if (m_primary) {  // figure-level settings come from the first panel
        p->setFont(font(st.fontSize));
        p->setBackground(st.figureFace);
        applyFigureMargins(st);
    }
    m_rect->setBackground(m_twinHost ? QBrush(Qt::NoBrush) : QBrush(st.axesFace));  // a twin is see-through
    QPen diagPen(st.axesEdge, 1, Qt::DashLine);  // the y = x line follows the frame colour
    diagPen.setCosmetic(true);
    m_diagonal->setPen(diagPen);

    auto cosmetic = [](const QColor& c, double w, Qt::PenStyle style = Qt::SolidLine) {
        QPen pen(c, w, style, Qt::FlatCap);
        pen.setCosmetic(true);
        return pen;
    };
    for (QCPAxis* axis : m_rect->axes()) {
        const bool isX = axis->orientation() == Qt::Horizontal;
        const TickStyle& ts = isX ? st.xtick : st.ytick;
        const bool mirror = axis == m_x2 || axis == m_y2;
        axis->setBasePen(cosmetic(st.axesEdge, st.axesLineWidth));
        axis->setTickPen(cosmetic(st.axesEdge, ts.width));
        axis->setSubTickPen(cosmetic(st.axesEdge, ts.width));
        const double inMaj = ts.direction == "out" ? 0 : ts.majorSize;
        const double outMaj = ts.direction == "in" ? 0 : ts.majorSize;
        const double inMin = ts.direction == "out" ? 0 : ts.minorSize;
        const double outMin = ts.direction == "in" ? 0 : ts.minorSize;
        axis->setTickLength(int(std::lround(inMaj)), int(std::lround(outMaj)));
        axis->setSubTickLength(int(std::lround(inMin)), int(std::lround(outMin)));
        const bool ticksOn = !mirror || ts.mirror;
        axis->setTicks(ticksOn);
        axis->setSubTicks(ticksOn && ts.minorVisible);
        axis->setTickLabelFont(font(ts.labelSize));
        axis->setTickLabelColor(ts.labelColor);
        applyNumberFormat(axis, st);
        if (auto t = axis->ticker().dynamicCast<StyledTicker>()) {
            t->unicodeMinus = st.unicodeMinus;
            int count = std::max(1, ts.count);
            if (!isX && m_maxTicksY > 0) count = std::min(count, m_maxTicksY);  // short panels (timeline rows)
            if (!isX && m_autoTicksY > 0) count = std::min(count, m_autoTicksY);
            if (isX && m_autoTicksX > 0) count = std::min(count, m_autoTicksX);  // wide labels
            t->setTickCount(count);
        }
        axis->grid()->setPen(cosmetic(st.gridColor, st.gridWidth, gridPenStyle(st.gridStyle)));
        axis->grid()->setSubGridPen(cosmetic(st.minorGridColor, st.gridWidth, gridPenStyle(st.gridStyle)));
        axis->grid()->setSubGridVisible(!mirror && st.minorGrid);
        axis->setLabelColor(st.labelColor);
        axis->setLabelFont(font(st.labelSize));
        axis->setPadding(0);
    }
    // Mirrored axes follow the primary tick ranges (setupFullAxesBox).
    m_x2->setTicker(m_x->ticker());
    m_y2->setTicker(m_y->ticker());
    for (QCPAxis* axis : {m_x, m_y})
        if (auto t = axis->ticker().dynamicCast<QCPAxisTickerLog>()) t->setSubTickCount(8);

    // Legend
    QCPLegend* lg = m_legend;
    lg->setFont(font(st.legendFontSize));
    lg->setTextColor(st.labelColor);
    lg->setBorderPen(st.legendFrame ? QPen(st.legendEdge) : QPen(Qt::NoPen));
    lg->setBrush(st.legendFrame ? QBrush(st.legendFace) : QBrush(Qt::NoBrush));
    lg->setRowSpacing(st.legendFrame ? 0 : 2);
    applyLegendLoc(st);

    // In-frame label (e.g. "**CMS** *Simulation*")
    const Qt::Alignment ia = locToAlignment(st.labelInsideLoc);
    m_insideLabel->setText(st.labelInside, font(st.labelInsideSize), st.mathText);
    m_insideLabel->setColor(st.labelColor);
    m_insideLabel->setPositionAlignment(ia);
    m_insideLabel->position->setCoords(ia & Qt::AlignLeft ? 0.03 : 0.97, ia & Qt::AlignTop ? 0.03 : 0.97);
    m_insideLabel->setVisible(m_primary && m_panelVisible && !st.labelInside.isEmpty());  // first panel only

    // Peaks
    PeakAppearance pa = m_peaks->appearance();
    pa.color = st.peakColor;
    pa.labelColor = st.peakLabelColor;
    pa.crossSize = st.peakSize;
    pa.lineWidth = st.peakLineWidth;
    pa.halo = labelBox(st);
    pa.halo.setAlpha(200);
    pa.fontSize = st.peakLabelSize;
    pa.fontFamily = font(st.peakLabelSize);
    pa.math = st.mathText;
    m_peaks->setAppearance(pa);
    m_region.label->setFont(font(st.xtick.labelSize));
    m_region.label->setBrush(labelBox(st));
    m_region.label->setColor(st.labelColor);

    for (const auto& m : m_model->markers()) applyMarker(m.id);
    for (const auto& a : m_model->annotations()) applyAnnotation(a.id);
    applyAxesInfo();
    updateColorBar();  // fonts / colours, and its margin (reset above with the axis padding)
}

void PlotRenderer::setOwnTitle(bool on)
{
    if (on == m_ownTitle) return;
    m_ownTitle = on;
    applyAxesInfo();
    updateHeader();
    replot();
}

void PlotRenderer::applyFigureMargins(const Style& st)
{
    // Figure padding plus room for the figure-wide axis labels.
    const AxesInfo& info = m_model->axesInfo();
    auto make = [this](QCPAbstractItem*& item, bool vertical) {
        if (!item) {
            item = new FigureLabelItem(m_plot, vertical);
            item->setLayer(QLatin1String("axes"));
            connect(m_plot, &QCustomPlot::afterLayout, this, [this, item, vertical] {
                auto* l = static_cast<FigureLabelItem*>(item);
                const QRect r = m_plot->plotLayout()->rect();  // inside the margins
                l->centre = vertical ? QPointF(r.left() - l->thickness() / 2, r.center().y())
                                     : QPointF(r.center().x(), r.bottom() + l->thickness() / 2);
            });
        }
        return static_cast<FigureLabelItem*>(item);
    };
    FigureLabelItem* sx = make(m_supX, false);
    FigureLabelItem* sy = make(m_supY, true);
    for (FigureLabelItem* l : {sx, sy}) {
        l->font = font(st.labelSize);
        l->color = st.labelColor;
    }
    sx->text = info.supXLabel;
    sy->text = info.supYLabel;
    const int pad = int(std::lround(st.figurePadding));
    m_plot->plotLayout()->setMargins(QMargins(pad + int(sy->thickness()), pad, pad, pad + int(sx->thickness())));
}

void PlotRenderer::updateHeader()
{
    if (!m_primary) return;  // one header per figure
    applyFigureMargins(displayStyle());
    const AxesInfo& info = m_model->axesInfo();
    const Style st = displayStyle();
    // The header carries the figure title: the suptitle, or (single panel)
    // the panel's own title.
    const QString title = !info.suptitle.isEmpty() ? info.suptitle : m_ownTitle ? QString() : info.title;
    m_header->setCentreOnFigure(m_ownTitle);
    m_header->setTexts(title, font(st.titleSize, st.titleBold), st.titleColor, st.labelTopLeft,
                       st.labelTopRight, font(st.labelSize), st.labelColor, st.mathText);
    QCPLayoutGrid* layout = m_plot->plotLayout();
    const bool inLayout = layout->hasElement(0, 0) && layout->element(0, 0) == m_header;
    if (!m_header->isEmpty() && !inLayout) {
        layout->insertRow(0);
        layout->addElement(0, 0, m_header);
    } else if (m_header->isEmpty() && inLayout) {
        layout->take(m_header);
        layout->simplify();
    }
}

void PlotRenderer::applyLegendLoc(const Style& st)
{
    // The panel's own position, else the style's.
    const QString loc = m_model->axesInfo().legendLoc;
    const QString effective = loc.isEmpty() ? st.legendLoc : loc;
    m_legendBest = effective == "best";
    if (m_legendBest) return;  // placed before each replot (placeLegendBest)
    Qt::Alignment legendAlign = locToAlignment(effective);
    if (m_twinHost && loc.isEmpty()) {  // the twin's legend on the other side, so the two do not overlap
        if (legendAlign & Qt::AlignRight) legendAlign = (legendAlign & ~Qt::AlignRight) | Qt::AlignLeft;
        else if (legendAlign & Qt::AlignLeft) legendAlign = (legendAlign & ~Qt::AlignLeft) | Qt::AlignRight;
    }
    m_rect->insetLayout()->setInsetAlignment(0, legendAlign);
}

void PlotRenderer::placeLegendBest()
{
    if (!m_legend->visible()) return;
    const QRect box = m_rect->rect();
    const QSize size = m_legend->outerRect().size().isEmpty() ? m_legend->minimumOuterSizeHint()
                                                              : m_legend->outerRect().size();
    if (box.width() < 20 || box.height() < 20 || size.isEmpty()) return;
    // matplotlib's order of preference for ties.
    static const char* order[] = {"upper right", "upper left", "lower left", "lower right", "center right",
                                  "center left", "lower center", "upper center", "center"};
    // Line pieces of the visible data in pixels (at most ~2000 per dataset):
    // a candidate box is "covered" where pieces cross it, not only at vertices.
    QVector<QLineF> segs;
    auto collect = [&segs](const PlotRenderer* r) {
        for (const auto& d : r->m_model->datasets()) {
            if (!d.style.visible || d.x.isEmpty()) continue;
            const qsizetype step = std::max<qsizetype>(1, d.x.size() / 2000);
            QPointF prev;
            bool havePrev = false;
            for (qsizetype i = 0; i < d.x.size(); i += step) {
                if (!std::isfinite(d.x[i]) || !std::isfinite(d.y[i])) {
                    havePrev = false;
                    continue;
                }
                const QPointF p(r->m_x->coordToPixel(d.x[i]), r->m_y->coordToPixel(d.y[i]));
                const bool joined = d.style.lineStyle != LineStyle::None || d.style.fillColor.isValid();
                segs << QLineF(havePrev && joined ? prev : p, p);
                prev = p;
                havePrev = true;
            }
        }
    };
    collect(this);
    if (m_twin) {  // the twin's lines are drawn in the same box (its frame follows this pass's layout)
        m_twin->m_rect->setOuterRect(m_rect->rect());
        m_twin->m_rect->update(QCPLayoutElement::upLayout);
        collect(m_twin);
    }
    if (m_twinHost) collect(m_twinHost);                                  // stay off the host's data too
    // A twin keeps clear of its host's legend (both may be 'best').
    QRectF taken;
    if (m_twinHost && m_twinHost->m_legend->visible()) taken = m_twinHost->m_legend->outerRect();
    auto crosses = [](const QRectF& r, const QLineF& l) {
        if (r.contains(l.p1()) || r.contains(l.p2())) return true;
        if (l.p1() == l.p2()) return false;
        const QLineF edges[4] = {{r.topLeft(), r.topRight()}, {r.topRight(), r.bottomRight()},
                                 {r.bottomRight(), r.bottomLeft()}, {r.bottomLeft(), r.topLeft()}};
        for (const QLineF& e : edges)
            if (l.intersects(e, nullptr) == QLineF::BoundedIntersection) return true;
        return false;
    };
    const int margin = 10;
    Qt::Alignment best = Qt::AlignTop | Qt::AlignRight;
    qint64 bestCount = std::numeric_limits<qint64>::max();
    for (const char* name : order) {
        const Qt::Alignment a = locToAlignment(QString::fromLatin1(name));
        const int x = (a & Qt::AlignLeft) ? box.left() + margin
                      : (a & Qt::AlignRight) ? box.right() - margin - size.width()
                                              : box.center().x() - size.width() / 2;
        const int y = (a & Qt::AlignTop) ? box.top() + margin
                      : (a & Qt::AlignBottom) ? box.bottom() - margin - size.height()
                                               : box.center().y() - size.height() / 2;
        const QRectF r(x, y, size.width(), size.height());
        qint64 count = 0;
        for (const QLineF& l : segs) count += crosses(r, l);
        if (!taken.isEmpty() && taken.intersects(r)) count += 1000000;
        if (count < bestCount) {
            bestCount = count;
            best = a;
        }
        if (count == 0) break;
    }
    if (m_rect->insetLayout()->insetAlignment(0) != best) {
        m_rect->insetLayout()->setInsetAlignment(0, best);
        m_rect->insetLayout()->update(QCPLayoutElement::upLayout);  // move it in this pass
    }
}

void PlotRenderer::applyAxesInfo()
{
    if (m_twin) m_twin->syncLegend();  // its legend hides while this one lists its lines
    applyLegendLoc(displayStyle());
    const AxesInfo& info = m_model->axesInfo();
    const Style st = displayStyle();
    // Rich-text labels: QCustomPlot reserves the space (a blank label in the
    // label font plus extra padding for taller rich text), RichAxisLabels draws.
    const QFont lf = font(st.labelSize);
    m_axisLabels->setLabels(info.xLabel, info.yLabel, lf, st.labelColor, st.mathText);
    const double lineH = QFontMetricsF(lf).height();
    m_x->setLabel(info.xLabel.isEmpty() ? QString() : QStringLiteral(" "));
    m_y->setLabel(info.yLabel.isEmpty() ? QString() : QStringLiteral(" "));
    m_x->setLabelPadding(int(std::lround(st.labelPad + std::max(0.0, m_axisLabels->xSize().height() - lineH))));
    // Panel title above the frame: the top axis' label reserves the space.
    const QFont tf = font(st.titleSize, st.titleBold);
    // A panel shows its own title in grids, or when a suptitle takes the header.
    const bool ownTitle = (m_ownTitle || !info.suptitle.isEmpty()) && !info.title.isEmpty();
    m_axisLabels->setTitle(ownTitle ? info.title : QString(), tf, st.titleColor, st.mathText);
    m_x2->setLabelFont(tf);
    m_x2->setLabel(ownTitle ? QStringLiteral(" ") : QString());
    m_x2->setLabelPadding(int(std::lround(
        4 + std::max(0.0, m_axisLabels->titleSize().height() - QFontMetricsF(tf).height()))));
    m_y->setLabelPadding(int(std::lround(st.labelPad + std::max(0.0, m_axisLabels->ySize().height() - lineH))));
    m_x->grid()->setVisible(info.gridVisible);
    m_y->grid()->setVisible(info.gridVisible);
    // Linear / logarithmic scales (each with its own ticker).
    auto setScale = [](QCPAxis* a, QCPAxis* mirror, bool log, const QSharedPointer<QCPAxisTicker>& lin) {
        for (QCPAxis* ax : {a, mirror}) {
            if (log && ax->scaleType() != QCPAxis::stLogarithmic) {
                ax->setScaleType(QCPAxis::stLogarithmic);
                auto t = QSharedPointer<LogTicker>::create();
                t->setLogBase(10);
                t->setSubTickCount(8);
                ax->setTicker(t);
            } else if (!log && ax->scaleType() != QCPAxis::stLinear) {
                ax->setScaleType(QCPAxis::stLinear);
                ax->setTicker(lin);
            }
        }
        a->setNumberFormat(log ? "eb" : a->numberFormat());
        if (log) a->setNumberPrecision(0);
        mirror->setTicker(a->ticker());
    };
    if (!m_linTickerX) m_linTickerX = m_x->ticker(), m_linTickerY = m_y->ticker();
    const bool xLogChanged = (m_x->scaleType() == QCPAxis::stLogarithmic) != info.xLog;
    const bool yLogChanged = (m_y->scaleType() == QCPAxis::stLogarithmic) != info.yLog;
    // Re-fit a switched axis that follows the data, or whose range cannot be
    // shown on a log axis (lower limit <= 0); user limits that fit are kept.
    const bool refitX = xLogChanged && (m_followX || (info.xLog && m_x->range().lower <= 0));
    const bool refitY = yLogChanged && (m_followY || (info.yLog && m_y->range().lower <= 0));
    {
        // QCustomPlot adjusts the range when the scale changes; that is not a
        // user limit, so the follow state stays as it was.
        const bool fx = m_followX, fy = m_followY;
        setScale(m_x, m_x2, info.xLog, m_linTickerX);
        setScale(m_y, m_y2, info.yLog, m_linTickerY);
        m_followX = fx;
        m_followY = fy;
    }
    if ((refitX || refitY) && (!m_model->datasets().empty() || !m_model->matrices().empty())) {
        const bool fx = m_followX, fy = m_followY;
        autoscale(refitX, refitY);
        // A forced re-fit (limits not showable on log) does not turn following back on.
        m_followX = fx;
        m_followY = fy;
    }
    // Custom ticks replace the axis' ticker (and are taken away again when
    // switched off, restoring whatever ticker the axis had, e.g. clock time).
    const bool unicodeMinus = st.unicodeMinus;
    auto setCustomTicks = [this, unicodeMinus](QCPAxis* a, QCPAxis* mirror, bool on, const QVector<double>& pos,
                             const QStringList& labels, QSharedPointer<QCPAxisTicker>& saved) {
        if (on) {
            if (!saved) saved = a->ticker();
            auto t = QSharedPointer<QCPAxisTickerText>::create();
            for (qsizetype i = 0; i < pos.size(); ++i) {
                // Numbers get the typographic minus (if the style uses it);
                // text labels are shown as written ("pre-test").
                QString text = i < labels.size() ? labels[i] : QString::number(pos[i], 'g', 6);
                if (i >= labels.size() && unicodeMinus) text.replace('-', QChar(0x2212));
                t->addTick(pos[i], text);
            }
            t->setSubTickCount(0);
            a->setTicker(t);
            mirror->setTicker(t);
        } else if (saved) {
            // The saved ticker belongs to the scale at the time; if the scale
            // changed meanwhile, use one that fits the current scale.
            const bool log = a->scaleType() == QCPAxis::stLogarithmic;
            QSharedPointer<QCPAxisTicker> t = saved;
            if (log != !saved.dynamicCast<QCPAxisTickerLog>().isNull()) {
                if (log) {
                    auto lt = QSharedPointer<LogTicker>::create();
                    lt->setLogBase(10);
                    lt->setSubTickCount(8);
                    t = lt;
                } else {
                    t = a == m_x ? m_linTickerX : m_linTickerY;
                }
            }
            a->setTicker(t);
            mirror->setTicker(t);
            saved.reset();
        }
    };
    setCustomTicks(m_x, m_x2, info.customXTicks, info.xTicks, info.xTickLabels, m_tickerBeforeCustomX);
    setCustomTicks(m_y, m_y2, info.customYTicks, info.yTicks, info.yTickLabels, m_tickerBeforeCustomY);
    // Date / time labels on a linear x axis (custom ticks take precedence).
    if (!info.customXTicks && !info.xLog) {
        const bool isDate = !m_x->ticker().dynamicCast<DateTicker>().isNull();
        if (info.xTime && !isDate) {
            m_x->setTicker(QSharedPointer<DateTicker>::create());
            m_x2->setTicker(m_x->ticker());
        } else if (!info.xTime && isDate) {
            m_x->setTicker(m_linTickerX);
            m_x2->setTicker(m_linTickerX);
        }
    }
    // An axis switched back from log to linear gets the style's format again.
    for (QCPAxis* a : {m_x, m_y}) applyNumberFormat(a, st);
    m_x->setTickLabelRotation(-info.xTickRotation);  // QCustomPlot turns clockwise
    m_y->setTickLabelRotation(-info.yTickRotation);
    m_x->setRangeReversed(info.xReversed);
    m_x2->setRangeReversed(info.xReversed);
    m_y->setRangeReversed(info.yReversed);
    m_y2->setRangeReversed(info.yReversed);
    m_diagonal->setVisible(info.showDiagonal && m_panelVisible);
    PeakAppearance pa = m_peaks->appearance();
    pa.showLabels = info.showPeakLabels;
    m_peaks->setAppearance(pa);
    updateHeader();
    syncLegend();
    replotObjectLayers();
}

void PlotRenderer::setMaxTicksY(int n)
{
    if (n == m_maxTicksY) return;
    m_maxTicksY = n;
    // Only the y tick count changes: update the ticker and recompute the tick
    // vectors now, so the replot already in progress draws the new ticks
    // (a full applyStyle would only show on the next replot).
    if (auto t = m_y->ticker().dynamicCast<StyledTicker>()) {
        int count = std::max(1, displayStyle().ytick.count);
        if (n > 0) count = std::min(count, n);
        t->setTickCount(count);
    }
    m_rect->update(QCPLayoutElement::upPreparation);
}

bool PlotRenderer::settle()
{
    if (m_twinHost) {
        m_rect->setOuterRect(m_twinHost->m_rect->rect());
        m_rect->update(QCPLayoutElement::upPreparation);
        m_rect->update(QCPLayoutElement::upLayout);
        return measureTwinMargin();
    }
    const bool ticks = fitTickCounts();
    const bool margins = fitEndLabels();
    return ticks || margins;
}

bool PlotRenderer::fitTickCounts()
{
    // Fewer ticks where labels would run together: by label width on x, by
    // panel height on y (small ratio panels). Called after each layout pass;
    // repeats within the pass because fewer ticks can mean wider labels.
    const QRect ar = m_rect->rect();
    bool changed = false;
    if (m_compact) {  // compact rows (timeline): too short for two labels -> none
        // Decided from the row's share of the layout alone (its cell minus the
        // bottom margin, which the labels do not change), so the result does
        // not depend on earlier layouts: room for two labels plus the top half
        // of the upper one.
        // One decision for all rows, from the figure height and the number of
        // rows only (what fits on average after the title, time axis and
        // navigator), so it never depends on earlier layouts.
        const int fh = QFontMetrics(m_y->tickLabelFont()).height();
        const int rows = std::max(1, m_compactRows);
        const int share = (m_plot->viewport().height() - 220) / rows - 12;
        const bool room = share >= 2 * fh + fh / 2 + 2;
        if (m_y->tickLabels() != room) {
            m_y->setTickLabels(room);
            m_rect->update(QCPLayoutElement::upPreparation);
            changed = true;
        }
    }
    if (ar.width() < 20 || ar.height() < 20) return changed;
    const Style st = displayStyle();
    // Any automatic ticker (numbers, dates, log); not fixed or text ticks.
    auto adjustable = [](QCPAxis* axis) -> QSharedPointer<QCPAxisTicker> {
        QSharedPointer<QCPAxisTicker> t = axis->ticker();
        if (!t || t.dynamicCast<QCPAxisTickerText>() || t.dynamicCast<QCPAxisTickerFixed>()) return {};
        return t;
    };
    auto setCount = [&](QCPAxis* axis, int styleCount, int limit) {
        int count = std::max(1, styleCount);
        if (axis == m_y && m_maxTicksY > 0) count = std::min(count, m_maxTicksY);
        if (limit > 0) count = std::min(count, limit);
        if (auto t = adjustable(axis)) t->setTickCount(count);
    };
    // x: by label width (horizontal labels only; rotation is the user's way out).
    const int styleX = std::max(1, st.xtick.count);
    if (adjustable(m_x)) {
        if (!m_x->visible()) {
            if (m_autoTicksX != 0) {
                m_autoTicksX = 0;
                setCount(m_x, styleX, 0);
                changed = true;
            }
        } else {
            const QFontMetrics fm(m_x->tickLabelFont());
            for (int round = 0; round < 4; ++round) {
                int widest = 0;
                const QVector<QString> labels = m_x->tickVectorLabels();
                for (const QString& l : labels) widest = std::max(widest, fm.horizontalAdvance(l));
                if (widest == 0 || !m_x->tickLabels()) {
                    // Hidden labels (inner panels of a shared x): the same ticks as
                    // the partner that shows them, so grid lines line up.
                    // One partner, chosen the same way every pass: a labelled,
                    // visible x axis (not a twin), preferably in this column.
                    PlotRenderer* lead = nullptr;
                    for (PlotRenderer* p : m_shareX) {
                        if (p->m_twinHost || p == m_twin || !p->m_x->visible() || !p->m_x->tickLabels()) continue;
                        const QRect pr = p->m_rect->rect();
                        if (pr.left() == ar.left() && pr.width() == ar.width()) {
                            lead = p;
                            break;
                        }
                        if (!lead) lead = p;
                    }
                    if (lead && lead->m_autoTicksX != m_autoTicksX) {
                        m_autoTicksX = lead->m_autoTicksX;
                        setCount(m_x, styleX, m_autoTicksX);
                        m_rect->update(QCPLayoutElement::upPreparation);
                        changed = true;
                    }
                    break;
                }
                // Horizontal labels need their width; rotated ones (dates after
                // autofmt_xdate) their line height divided by sin(angle).
                const double angle = std::abs(m_x->tickLabelRotation()) * M_PI / 180.0;
                const int slot = angle > 0.02
                                     ? int(std::ceil(fm.height() / std::max(0.3, std::sin(angle)))) + 6
                                     : widest + fm.horizontalAdvance("00");  // label plus a gap
                const int fits = std::max(2, ar.width() / std::max(1, slot));
                int want = m_autoTicksX;
                if (labels.size() > fits)
                    want = std::max(2, (m_autoTicksX > 0 ? std::min(m_autoTicksX - 1, fits) : fits));
                else if (m_autoTicksX > 0 && fits >= 2 * labels.size())
                    want = (fits / 2 + 1 >= styleX) ? 0 : fits / 2 + 1;  // clear room: relax
                if (want == m_autoTicksX) break;
                m_autoTicksX = want;
                setCount(m_x, styleX, want);
                m_rect->update(QCPLayoutElement::upPreparation);  // new tick vectors and labels
                changed = true;
                if (want == 2) break;
            }
        }
    }
    // y: by panel height.
    if (adjustable(m_y)) {
        const QFontMetrics fm(m_y->tickLabelFont());
        const int styleY = std::max(1, st.ytick.count);
        const int limit = ar.height() / std::max(1, 2 * fm.height());
        const int want = limit >= styleY ? 0 : std::max(2, limit);
        if (want != m_autoTicksY) {
            m_autoTicksY = want;
            setCount(m_y, styleY, want);
            changed = true;
        }
    }
    if (changed) m_rect->update(QCPLayoutElement::upPreparation);
    return changed;
}

bool PlotRenderer::fitEndLabels()
{
    // QCustomPlot leaves out a tick label that would stick out of the widget,
    // so the first / last label ("Monday", "recovered") could vanish. Reserve
    // the room they need as minimum side margins and lay out again if needed.
    if (m_twinHost) return false;
    const QRect ar = m_rect->rect();
    if (ar.width() < 20 || ar.height() < 20) return applyEndMargins(0, 0, 0, 0);  // the base margins
    int needT = 0, needB = 0;
    if (m_y->visible() && m_y->tickLabels()) {  // y labels are centred on their ticks
        const QFontMetrics fy(m_y->tickLabelFont());
        for (double t : m_y->tickVector()) {
            const double py = m_y->coordToPixel(t);
            if (py < ar.top() - 1 || py > ar.bottom() + 1) continue;
            needT = std::max(needT, int(std::ceil(fy.height() / 2.0 - (py - ar.top()))) + 2);
            needB = std::max(needB, int(std::ceil(fy.height() / 2.0 - (ar.bottom() - py))) + 2);
        }
    }
    if (!m_x->visible() || !m_x->tickLabels()) return applyEndMargins(0, needT, 0, needB);
    const QVector<double> ticks = m_x->tickVector();
    const QVector<QString> labels = m_x->tickVectorLabels();
    const QFontMetrics fm(m_x->tickLabelFont());
    const double rot = -m_x->tickLabelRotation() * M_PI / 180.0;  // counter-clockwise, as set
    int needL = 0, needR = 0;
    for (int i = 0; i < ticks.size() && i < labels.size(); ++i) {
        const double px = m_x->coordToPixel(ticks[i]);
        if (px < ar.left() - 1 || px > ar.right() + 1) continue;
        const double w = fm.horizontalAdvance(labels[i]);
        // Rotated labels hang to the left of their tick (their end at the tick).
        const double left = std::abs(rot) > 0.01 ? w * std::cos(rot) : w / 2;
        const double right = std::abs(rot) > 0.01 ? fm.height() / 2.0 : w / 2;
        needL = std::max(needL, int(std::ceil(left - (px - ar.left()))) + 3);
        needR = std::max(needR, int(std::ceil(right - (ar.right() - px))) + 3);
    }
    return applyEndMargins(needL, needT, needR, needB);
}

bool PlotRenderer::applyEndMargins(int l, int t, int r, int b)
{
    // The base minimum margins (QCustomPlot's 15 px, or tighter for timeline
    // rows) grow only where end labels need more room.
    const QMargins& m = m_baseMargins;
    const QMargins want(std::max(m.left(), l), std::max(m.top(), t), std::max(m.right(), r), std::max(m.bottom(), b));
    if (want == m_rect->minimumMargins()) return false;
    m_rect->setMinimumMargins(want);
    QCPLayoutGrid* layout = m_plot->plotLayout();
    layout->update(QCPLayoutElement::upPreparation);
    layout->update(QCPLayoutElement::upMargins);
    layout->update(QCPLayoutElement::upLayout);
    return true;
}

}  // namespace gp
