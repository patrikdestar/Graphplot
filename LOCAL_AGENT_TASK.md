# Task: make Graphplot fast on big data (run on the user's machine)

## Goal
Graphplot is slow when the user's real workload opens big files, even though
all CPU threads are busy. Find out **where the time actually goes** in that
workload, then make it faster. Use multiple cores where that really helps;
most of the gain will probably come from doing less work.

## The workload (only exists on this machine)
```bash
~/.cache/pypoetry/virtualenvs/thesimulate-W8pCszh8-py3.12/bin/python \
  ~/Desktop/SVDC/chrono_tutorial/project_l1b_tarmac/compare_drive.py replayB --show hull
```
- First read `compare_drive.py`. Record which `plotter` / `plotter.pyplot` calls
  it makes, with which array sizes, and how often:
  - figure vs. timeline;
  - `plot` / `scatter` / `load_csv` / `imshow`;
  - calls from worker threads;
  - calls made in a loop.
- Check which Graphplot build that virtualenv imports:
  `python -c "import plotter; print(plotter.__file__)"`. It must be the build
  you change, so rebuild into it or set `PYTHONPATH`.
- Check which part is slow:
  - the script's own computation before plotting;
  - loading or handing over the data;
  - opening and drawing the window;
  - interaction afterwards (pan, zoom, timeline cursor hover, dragging the
    navigator window).

## Repository
- Repo: `patrikdestar/Graphplot`. Branch: `claude/jolly-cannon-4ux787`
  (`git pull` first).
- Language and libraries: C++20, Qt 6, vendored QCustomPlot 2.1.1, and a
  pybind11 module `plotter`.
- Build with symbols:
  `cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo && cmake --build build -j`
- Tests (must stay green):
  `QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure`

## Step 1 – Measure before changing anything
1. **Which threads are busy?** Run `top -H -p <pid>` while the script is slow.
   Note the thread names and their CPU use.
2. **Python plus native stacks:**
   - `pip install py-spy`
   - then `py-spy record --native -o profile.svg -- <command above>`
   - or `py-spy dump --native --pid <pid>` while it hangs.
3. **Native hotspots:** `perf record -g -p <pid>`, then `perf report`.
   Alternatively, use `hotspot`.
4. **Write down numbers.** For each slow phase, record its wall time and the
   data size: number of points, signals and rows. Every later change is judged
   against these numbers.

"All threads busy" may not come from Graphplot at all. Graphplot's own code
has no thread pools. Possible sources:
- NumPy / BLAS / SciPy in the script. Test with `OMP_NUM_THREADS=1
  OPENBLAS_NUM_THREADS=1`.
- Qt's internal image-scaling threads.
- Mesa's llvmpipe software rendering.

Identify the source before optimising.

## What was already checked (cloud session, without the workload)
- Python → C++ data transfer is a single `memcpy` per array. It is not a
  bottleneck.
- Calls from worker threads use `BlockingQueuedConnection`. There is no busy
  spinning, but each call waits for the GUI thread. Many small calls from a
  thread are therefore slow.
- File loaders are single-threaded and slow per byte:
  - `src/model/DataLoader.cpp`: `loadColumnFile`, `loadMatrixFile`;
  - `src/model/TimeSeriesLoader.cpp`: `loadTimeSeriesCsv`.

  They read line by line with `QTextStream`, split into a `QStringList` and
  parse with `QString::toDouble`, one row at a time.
- Rendering is in `src/render/PlotRenderer.cpp`, around line 1058
  (`applyDatasetData`):
  - Data with increasing x becomes a `QCPGraph`. It has adaptive sampling and
    is fine for big lines.
  - Data with **unsorted x** (a trajectory or hull outline) becomes a
    `QCPCurve`. It has **no** sampling and draws every point. This is a
    likely hotspot for "hull" or XY-path data.
  - Antialiasing is on for all plottables (line ~603). That is expensive with
    millions of points in software rendering.
- The timeline (`src/gui/Timeline.cpp`) has one QCustomPlot per row plus a
  navigator. Check whether moving the mouse or dragging the window replots
  every row, and the navigator, with full data.

## Step 2 – Fix what the measurements point to
Candidate fixes, in rough order of expected payoff. Do only those the
profile supports.
1. **Draw less.**
   - Downsample per pixel column (min/max envelope) for both `QCPGraph` and
     `QCPCurve`. For unsorted XY data, decimate in screen space: skip points
     closer than about 0.5 px to the last drawn point.
   - Keep full-resolution data for exports, statistics, the region and the
     cursor readout.
2. **Replot less.**
   - Coalesce replots: one queued replot per event-loop pass, not one per
     call.
   - On cursor hover, repaint only the cursor overlay layer
     (`QCPLayer::lmBuffered` and `layer->replot()`), not all data.
   - Batch many calls from Python into one replot.
3. **Turn off antialiasing for big plottables** while panning, zooming or
   dragging, or above roughly 100k visible points. Restore it for the final
   frame and for exports.
4. **Multicore where it is real work:**
   - Parse CSV in parallel: read the whole file (or mmap it), split it into
     chunks at line boundaries, parse each chunk with `std::from_chars` via
     `QtConcurrent` or `std::thread`, then concatenate.
   - Keep the current behaviour exactly: separator detection, quotes,
     `nan` / empty → NaN, the header row, comment lines, and the line numbers
     in error messages.
   - Compute per-row downsampling in parallel.
   - Calculate contours per level in parallel (`src/model/Contour.cpp`).
5. **OpenGL** (`QCustomPlot::setOpenGl(true)`, needs `QCUSTOMPLOT_USE_OPENGL`).
   Only try this if the profile shows painting is still the cost after
   steps 1–3. Test it on this machine's GPU or driver.

## Step 3 – Prove it
- Re-run the same workload and report before/after wall times for each phase.
- Add regression tests in `tests/test_graphplot.cpp` and `tests/test_python.py`:
  - downsampled drawing keeps the min/max envelope;
  - the parallel loader gives identical results and errors to the old one on
    the existing test files.
- Add a small benchmark script (for example `tools/bench_big.py`) that
  generates synthetic big data (about 5M-point line, 1M-point unsorted XY
  path, 10-row timeline × 2M points, 500 MB CSV) and times load, first draw
  and replot.

## Rules
- Work and push only on `claude/jolly-cannon-4ux787`. Don't open a PR unless
  asked.
- Keep the build passing on Ubuntu 22.04 (Qt 6.2), Ubuntu 24.04 (Qt 6.4) and
  Windows (MSVC, Qt 6.8). The CI workflow `.github/workflows/release.yml`
  must stay green.
- Don't change Graphplot's visible output except where intended. Exports stay
  full quality.
- Keep commits small and the messages clear. Don't put model names or
  identifiers in commits or files.
- Finish with a short report:
  - what was slow (with numbers);
  - what changed;
  - before/after times;
  - anything not done and why.
