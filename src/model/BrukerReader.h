// Copyright (c) 2026 Justinas Minkevicius. All rights reserved. See LICENSE.
// Reader for Bruker TopSpin processed spectra: 1D (pdata/<n>/1r) and
// 2D (pdata/<n>/2rr).
//
// File layout (as implemented by TopSpin and documented by nmrglue):
//  * procs  - parameters of the direct dimension F2 (x axis); the only
//             parameter file of a 1D spectrum
//  * proc2s - parameters of the indirect dimension F1 (y axis, 2D only)
//  * 1r     - real part of a 1D spectrum, SI points in a row
//  * 2rr    - real/real data, stored in submatrix tiles of XDIM(F1) x XDIM(F2)
//             points, tiles row-major
//  * samples are int32 (DTYPP = 0) or float64 (DTYPP = 2), byte order
//    BYTORDP (0 = little, 1 = big endian)
//  * value  = stored * 2^NC_proc
//  * ppm of point i = OFFSET - i * SW_p / (SF * SI)    (point 0 = left/high ppm)
#pragma once

#include "PlotTypes.h"

#include <QMap>
#include <QString>

namespace gp {

// Parses a JCAMP-DX style Bruker parameter file ("##$KEY= value").
// Returns an empty map and sets *error if the file cannot be read.
QMap<QString, QString> readBrukerParameters(const QString& fileName, QString* error = nullptr);

// Paths accepted by the readers: the pdata/<n> directory, the 1r / 2rr file
// itself, or the experiment directory (then pdata/1 is used, or the
// lowest-numbered pdata/<n> holding a spectrum if pdata/1 has none).

// Dimension of the processed spectrum at `path`: 2 (2rr), 1 (1r) or 0 if
// neither is there. A folder holding both counts as 2D.
int brukerDimension(const QString& path);

// Paths the app hands to the Bruker readers (command line, drag & drop):
// folders, and files named 1r or 2rr.
bool isBrukerPath(const QString& path);

struct BrukerSpectrum {
    Matrix matrix;        // x = F2 (direct), y = F1 (indirect), coordinates in ppm
    QString nucleusF2;    // e.g. "1H"
    QString nucleusF1;    // e.g. "13C"
    QString title;        // first line of pdata/<n>/title, if present
    QString error;        // empty on success
};

BrukerSpectrum readBruker2D(const QString& path);

struct BrukerSpectrum1D {
    // x in ppm (point 0 = highest ppm, as stored), y = intensity. The name is
    // "<data set>/<expno>" (plus the title, if any), so the spectra of a
    // series stay apart in the legend.
    Dataset dataset;
    QString nucleus;            // e.g. "1H"
    QString title;              // first line of pdata/<n>/title, if present
    double frequency = 0.0;     // SF: spectrometer frequency of the axis (MHz)
    QString error;              // empty on success
};

BrukerSpectrum1D readBruker1D(const QString& path);

// Write spectra in the same formats (used by tests and for round trips).
bool writeBruker2D(const QString& pdataDir, const Matrix& m, const QString& nucF2,
                   const QString& nucF1, double sfF2, double sfF1, int xdimF2, int xdimF1,
                   QString* error = nullptr);
// `y` holds evenly spaced points from `firstPpm` (point 0) to `lastPpm`.
bool writeBruker1D(const QString& pdataDir, const QVector<double>& y, double firstPpm,
                   double lastPpm, const QString& nucleus, double sf, QString* error = nullptr);

}  // namespace gp
