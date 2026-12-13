// Copyright (c) 2026 Justinas Minkevicius. All rights reserved. See LICENSE.
#include "BrukerReader.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QTextStream>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>
#include <vector>

namespace gp {

QMap<QString, QString> readBrukerParameters(const QString& fileName, QString* error)
{
    QMap<QString, QString> params;
    QFile f(fileName);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (error) *error = QString("Cannot open '%1'").arg(fileName);
        return params;
    }
    static const QRegularExpression re(R"(^##\$?([^=]+)=\s*(.*)$)");
    QTextStream in(&f);
    while (!in.atEnd()) {
        const QString line = in.readLine();
        const auto m = re.match(line);
        if (!m.hasMatch()) continue;
        QString value = m.captured(2).trimmed();
        if (value.startsWith('<') && value.endsWith('>')) value = value.mid(1, value.size() - 2);
        params.insert(m.captured(1).trimmed(), value);
    }
    return params;
}

namespace {

double num(const QMap<QString, QString>& p, const char* key, bool* ok)
{
    bool good = false;
    const double v = p.value(key).toDouble(&good);
    if (!good && ok) *ok = false;
    return v;
}

bool hasSpectrum(const QDir& d)
{
    return QFileInfo::exists(d.filePath("2rr")) || QFileInfo::exists(d.filePath("1r"));
}

QString resolvePdataDir(const QString& path)
{
    QFileInfo fi(path);
    if (fi.isFile()) return fi.absolutePath();
    QDir d(path);
    if (hasSpectrum(d)) return d.absolutePath();
    const QDir first(d.filePath("pdata/1"));
    if (hasSpectrum(first)) return first.absolutePath();
    // Other processing numbers: the lowest-numbered pdata/<n> holding a spectrum.
    std::vector<std::pair<int, QString>> procnos;
    for (const QString& e : QDir(d.filePath("pdata")).entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        bool ok = false;
        const int n = e.toInt(&ok);
        if (ok) procnos.emplace_back(n, e);
    }
    std::sort(procnos.begin(), procnos.end());
    for (const auto& procno : procnos) {
        const QDir p(d.filePath("pdata/" + procno.second));
        if (hasSpectrum(p)) return p.absolutePath();
    }
    return d.absolutePath();
}

// Sample k of a 1r / 2rr file: int32 or float64, either byte order.
double decodeSample(const char* src, qsizetype k, bool isDouble, bool big)
{
    if (isDouble) {
        quint64 u;
        std::memcpy(&u, src + k * 8, 8);
        u = big ? qFromBigEndian(u) : qFromLittleEndian(u);
        double v;
        std::memcpy(&v, &u, 8);
        return v;
    }
    qint32 i;
    std::memcpy(&i, src + k * 4, 4);
    return double(big ? qFromBigEndian(i) : qFromLittleEndian(i));
}

QString readTitle(const QDir& pdata)
{
    QFile t(pdata.filePath("title"));
    if (!t.open(QIODevice::ReadOnly | QIODevice::Text)) return {};
    return QString::fromUtf8(t.readLine()).trimmed();
}

// AXNUC of a procs file. "off" or a missing value falls back to NUC1 in the
// experiment's acqus (pdata/<n>/../../acqus).
QString axisNucleus(const QMap<QString, QString>& procs, const QDir& pdata)
{
    QString nuc = procs.value("AXNUC").trimmed();
    if (!nuc.isEmpty() && nuc.compare("off", Qt::CaseInsensitive) != 0) return nuc;
    const auto acqus = readBrukerParameters(QDir(pdata.filePath("../..")).filePath("acqus"));
    nuc = acqus.value("NUC1").trimmed();
    return nuc.compare("off", Qt::CaseInsensitive) == 0 ? QString() : nuc;
}

// "<data set>/<expno>" for .../<data set>/<expno>/pdata/<procno> (plus
// " proc <n>" when the processing number is not 1); otherwise the folder name.
QString experimentName(const QString& pdataDir)
{
    const QFileInfo pd(pdataDir);
    QDir up = pd.dir();
    if (up.dirName() != "pdata") return pd.fileName();
    up.cdUp();
    const QString expno = up.dirName();
    up.cdUp();
    QString name = up.dirName() + "/" + expno;
    if (pd.fileName() != "1") name += " proc " + pd.fileName();
    return name;
}

// NC_proc for storing values as int32 with max |value| ~ 2^28.
int int32Exponent(const QVector<double>& values)
{
    double maxAbs = 0;
    for (double v : values)
        if (std::isfinite(v)) maxAbs = std::max(maxAbs, std::abs(v));
    return maxAbs > 0 ? int(std::floor(std::log2(maxAbs))) - 28 : 0;
}

qint32 storedInt32(double v, double scale)
{
    if (!std::isfinite(v)) v = 0;  // int32 has no NaN
    return qToLittleEndian(qint32(std::lround(v * scale)));
}

// A procs-style parameter file for an axis of `si` points from `first` to
// `last` ppm (int32 little-endian samples; XDIM only when > 0).
bool writeProcsFile(const QString& fileName, int si, int xdim, double sf, double first,
                    double last, const QString& nucleus, int nc)
{
    QFile f(fileName);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) return false;
    const double step = (first - last) / (si - 1);
    QTextStream s(&f);
    s << "##TITLE= Parameter file, Graphplot\n##JCAMPDX= 5.0\n"
      << "##$AXNUC= <" << nucleus << ">\n"
      << "##$BYTORDP= 0\n##$DTYPP= 0\n"
      << "##$NC_proc= " << nc << "\n"
      << "##$OFFSET= " << QString::number(first, 'g', 17) << "\n"
      << "##$SF= " << QString::number(sf, 'g', 17) << "\n"
      << "##$SI= " << si << "\n"
      << "##$SW_p= " << QString::number(step * sf * si, 'g', 17) << "\n";
    if (xdim > 0) s << "##$XDIM= " << xdim << "\n";
    s << "##END=\n";
    return true;
}

}  // namespace

int brukerDimension(const QString& path)
{
    const QFileInfo fi(path);
    if (!fi.exists()) return 0;
    if (fi.isFile() && fi.fileName() == "1r") return 1;  // the file itself decides
    if (fi.isFile() && fi.fileName() == "2rr") return 2;
    const QDir d(resolvePdataDir(path));
    if (QFileInfo::exists(d.filePath("2rr"))) return 2;
    if (QFileInfo::exists(d.filePath("1r"))) return 1;
    return 0;
}

bool isBrukerPath(const QString& path)
{
    const QFileInfo fi(path);
    return fi.isDir() || fi.fileName() == "1r" || fi.fileName() == "2rr";
}

BrukerSpectrum readBruker2D(const QString& path)
{
    BrukerSpectrum out;
    const QString dir = resolvePdataDir(path);
    QDir d(dir);
    QString err;
    const auto p2 = readBrukerParameters(d.filePath("procs"), &err);   // F2
    if (p2.isEmpty()) {
        out.error = err.isEmpty() ? "procs file is empty" : err;
        return out;
    }
    const auto p1 = readBrukerParameters(d.filePath("proc2s"), &err);  // F1
    if (p1.isEmpty()) {
        out.error = "proc2s not found - is this a 2D processed data set? (" + err + ")";
        return out;
    }
    bool ok = true;
    // Sizes are bounded before converting to int (a corrupt SI must not overflow).
    const double si2d = num(p2, "SI", &ok), si1d = num(p1, "SI", &ok);
    if (!(si2d >= 2 && si2d <= 1 << 20 && si1d >= 2 && si1d <= 1 << 20)) {
        out.error = "SI out of range in procs / proc2s";
        return out;
    }
    const int si2 = int(si2d), si1 = int(si1d);
    int xd2 = int(num(p2, "XDIM", nullptr)), xd1 = int(num(p1, "XDIM", nullptr));
    const double sw2 = num(p2, "SW_p", &ok), sw1 = num(p1, "SW_p", &ok);
    const double sf2 = num(p2, "SF", &ok), sf1 = num(p1, "SF", &ok);
    const double off2 = num(p2, "OFFSET", &ok), off1 = num(p1, "OFFSET", &ok);
    if (!ok || si1 < 2 || si2 < 2 || sf1 <= 0 || sf2 <= 0) {
        out.error = "Missing or invalid SI / SW_p / SF / OFFSET in procs or proc2s";
        return out;
    }
    if (xd2 <= 0 || si2 % xd2 != 0) xd2 = si2;  // no tiling
    if (xd1 <= 0 || si1 % xd1 != 0) xd1 = si1;
    const bool big = p2.value("BYTORDP").trimmed() == "1";
    const bool isDouble = p2.value("DTYPP").trimmed() == "2";
    const double scale = std::pow(2.0, p2.value("NC_proc").toDouble());

    QFile f(d.filePath("2rr"));
    if (!f.open(QIODevice::ReadOnly)) {
        out.error = QString("Cannot open '%1'").arg(f.fileName());
        return out;
    }
    const qsizetype n = qsizetype(si1) * si2;
    const qsizetype bytes = n * (isDouble ? 8 : 4);
    const QByteArray raw = f.readAll();
    if (raw.size() < bytes) {
        out.error = QString("2rr has %1 bytes, expected %2 (SI %3 x %4)")
                        .arg(raw.size()).arg(bytes).arg(si1).arg(si2);
        return out;
    }

    Matrix& m = out.matrix;
    m.nx = si2;
    m.ny = si1;
    m.z.resize(n);
    const char* src = raw.constData();
    const int tilesX = si2 / xd2;
    qsizetype k = 0;  // running index in file order
    const int tilesY = si1 / xd1;
    for (int ty = 0; ty < tilesY; ++ty)
        for (int tx = 0; tx < tilesX; ++tx)
            for (int r = 0; r < xd1; ++r)
                for (int c = 0; c < xd2; ++c, ++k) {
                    const int row = ty * xd1 + r, col = tx * xd2 + c;
                    m.z[qsizetype(row) * si2 + col] = decodeSample(src, k, isDouble, big) * scale;
                }

    const double step2 = sw2 / (sf2 * si2), step1 = sw1 / (sf1 * si1);
    m.x0 = off2;
    m.x1 = off2 - (si2 - 1) * step2;
    m.y0 = off1;
    m.y1 = off1 - (si1 - 1) * step1;

    out.nucleusF2 = p2.value("AXNUC");
    out.nucleusF1 = p1.value("AXNUC");
    out.title = readTitle(d);
    // Name: <experiment folder>/<expno> if available, else the title.
    const QDir expDir(QFileInfo(dir + "/../..").absoluteFilePath());
    m.name = out.title.isEmpty() ? expDir.dirName() + " (" + QFileInfo(dir).fileName() + ")"
                                 : out.title;
    return out;
}

BrukerSpectrum1D readBruker1D(const QString& path)
{
    BrukerSpectrum1D out;
    const QDir d(resolvePdataDir(path));
    QString err;
    const auto p = readBrukerParameters(d.filePath("procs"), &err);
    if (p.isEmpty()) {
        out.error = err.isEmpty() ? "procs file is empty" : err;
        return out;
    }
    bool ok = true;
    // Bounded before converting to int (a corrupt SI must not overflow).
    const double sid = num(p, "SI", &ok);
    if (!(sid >= 2 && sid <= 1 << 26)) {
        out.error = "SI out of range in procs";
        return out;
    }
    const int si = int(sid);
    const double sw = num(p, "SW_p", &ok), sf = num(p, "SF", &ok), off = num(p, "OFFSET", &ok);
    if (!ok || !(sw > 0) || !(sf > 0) || !std::isfinite(sw) || !std::isfinite(sf) ||
        !std::isfinite(off)) {
        out.error = "Missing or invalid SI / SW_p / SF / OFFSET in procs";
        return out;
    }
    const bool big = p.value("BYTORDP").trimmed() == "1";
    const bool isDouble = p.value("DTYPP").trimmed() == "2";
    const double scale = std::pow(2.0, p.value("NC_proc").toDouble());

    QFile f(d.filePath("1r"));
    if (!f.open(QIODevice::ReadOnly)) {
        out.error = QString("Cannot open '%1'").arg(f.fileName());
        return out;
    }
    const qsizetype bytes = qsizetype(si) * (isDouble ? 8 : 4);
    if (f.size() < bytes) {
        out.error = QString("1r has %1 bytes, expected %2 (SI %3)").arg(f.size()).arg(bytes).arg(si);
        return out;
    }
    const QByteArray raw = f.read(bytes);
    if (raw.size() < bytes) {
        out.error = QString("Cannot read '%1'").arg(f.fileName());
        return out;
    }

    Dataset& ds = out.dataset;
    ds.x.resize(si);
    ds.y.resize(si);
    const double step = sw / (sf * si);
    for (int i = 0; i < si; ++i) {
        ds.x[i] = off - i * step;
        ds.y[i] = decodeSample(raw.constData(), i, isDouble, big) * scale;
    }
    out.nucleus = axisNucleus(p, d);
    out.frequency = sf;
    out.title = readTitle(d);
    const QString exp = experimentName(d.absolutePath());
    ds.name = out.title.isEmpty() ? exp : QString("%1 (%2)").arg(out.title, exp);
    return out;
}

bool writeBruker2D(const QString& pdataDir, const Matrix& m, const QString& nucF2,
                   const QString& nucF1, double sfF2, double sfF1, int xdimF2, int xdimF1,
                   QString* error)
{
    // Validate first: tiles must divide the grid exactly, axes need >= 2 points.
    if (m.nx < 2 || m.ny < 2 || m.z.size() != qsizetype(m.nx) * m.ny || xdimF2 <= 0 || xdimF1 <= 0 ||
        m.nx % xdimF2 != 0 || m.ny % xdimF1 != 0 || !(sfF2 > 0) || !(sfF1 > 0)) {
        if (error) *error = "invalid grid, submatrix size or spectrometer frequency";
        return false;
    }
    QDir().mkpath(pdataDir);
    QDir d(pdataDir);
    const int nc = int32Exponent(m.z);
    if (!writeProcsFile(d.filePath("procs"), m.nx, xdimF2, sfF2, m.x0, m.x1, nucF2, nc) ||
        !writeProcsFile(d.filePath("proc2s"), m.ny, xdimF1, sfF1, m.y0, m.y1, nucF1, nc)) {
        if (error) *error = "cannot write parameter files";
        return false;
    }
    QFile f(d.filePath("2rr"));
    if (!f.open(QIODevice::WriteOnly)) {
        if (error) *error = "cannot write 2rr";
        return false;
    }
    const double scale = std::pow(2.0, -nc);
    QByteArray raw;
    raw.resize(qsizetype(m.nx) * m.ny * 4);
    qsizetype k = 0;
    for (int ty = 0; ty < m.ny / xdimF1; ++ty)
        for (int tx = 0; tx < m.nx / xdimF2; ++tx)
            for (int r = 0; r < xdimF1; ++r)
                for (int c = 0; c < xdimF2; ++c, ++k) {
                    const double v = m.z[qsizetype(ty * xdimF1 + r) * m.nx + tx * xdimF2 + c];
                    const qint32 i = storedInt32(v, scale);
                    std::memcpy(raw.data() + k * 4, &i, 4);
                }
    if (f.write(raw) != raw.size()) {
        if (error) *error = "cannot write 2rr (disk full?)";
        return false;
    }
    return true;
}

bool writeBruker1D(const QString& pdataDir, const QVector<double>& y, double firstPpm,
                   double lastPpm, const QString& nucleus, double sf, QString* error)
{
    // TopSpin stores point 0 at the high-ppm end, so first > last.
    if (y.size() < 2 || y.size() > (1 << 26) || !(sf > 0) || !std::isfinite(firstPpm) ||
        !std::isfinite(lastPpm) || !(firstPpm > lastPpm)) {
        if (error) *error = "invalid 1D spectrum: needs >= 2 points, firstPpm > lastPpm and SF > 0";
        return false;
    }
    if (!QDir().mkpath(pdataDir)) {
        if (error) *error = QString("cannot create '%1'").arg(pdataDir);
        return false;
    }
    QDir d(pdataDir);
    const int nc = int32Exponent(y);
    if (!writeProcsFile(d.filePath("procs"), int(y.size()), 0, sf, firstPpm, lastPpm, nucleus, nc)) {
        if (error) *error = "cannot write procs";
        return false;
    }
    QFile f(d.filePath("1r"));
    if (!f.open(QIODevice::WriteOnly)) {
        if (error) *error = "cannot write 1r";
        return false;
    }
    const double scale = std::pow(2.0, -nc);
    QByteArray raw;
    raw.resize(y.size() * 4);
    for (qsizetype k = 0; k < y.size(); ++k) {
        const qint32 i = storedInt32(y[k], scale);
        std::memcpy(raw.data() + k * 4, &i, 4);
    }
    if (f.write(raw) != raw.size()) {
        if (error) *error = "cannot write 1r (disk full?)";
        return false;
    }
    return true;
}

}  // namespace gp
