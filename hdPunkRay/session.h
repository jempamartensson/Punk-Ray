// Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
// SPDX-License-Identifier: Apache-2.0
// hdPunkRay: runs pbrt-v4 as a child process and receives its progressive image
// through pbrt's display-server (tev) protocol on a localhost socket.
#ifndef HDPUNKRAY_SESSION_H
#define HDPUNKRAY_SESSION_H

#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <sys/types.h>

namespace punkray {

// PUNKRAY_TIMING=1: each render start's phases on stderr, in seconds since
// TimingMark (the start of StartRender).
bool TimingOn();
void TimingMark();
void TimingNote(const std::string &what);

// SCENEAPI step 13: one prim's part of the world (a light, a material's
// textures, a geom), keyed by its path.
// SCENEAPI step 14: a chunk's data that its text names ("buffer P" "name").
struct SessionBuffer {
    enum Type { Float, Int, Point2, Point3, Normal3 };
    std::string name;
    Type type = Float;
    size_t count = 0;  // elements
    std::shared_ptr<const void> data;
};
struct SessionChunk {
    std::string key, text;
    std::vector<SessionBuffer> buffers;
};

class PbrtSession {
public:
    PbrtSession();
    ~PbrtSession();

    // Kill any running render, then start pbrt on sceneFile. The scene's Film
    // must write to outputPfm with resolution width x height.
    // extraArgs go on pbrt's command line before the scene (e.g. --wavefront).
    // persistent (GPUPLAN L4 B): pbrt runs as `--serve --persistent` and stays
    // between renders; a scene that changes only camera, film or sampler
    // renders against the world it built for the previous one (pbrt decides;
    // otherwise it declines, exits, and a new process takes the scene).
    // warmSpare (L4 A, GPU): a new process comes from a spare started ahead
    // with the same command line (process and GPU start-up done), and the next
    // spare starts right away.
    bool Start(const std::string &pbrtExe, const std::string &sceneFile,
               const std::string &outputPfm, const std::string &logFile,
               int width, int height, int nThreads,
               const std::vector<std::string> &extraArgs = {},
               bool persistent = false, bool warmSpare = false);

    // SCENEAPI.md step 4b: the scene goes through the scene API instead of
    // a file: sceneText (the .pbrt text StartRender writes) is read on this
    // side (punkray::SceneBuilder) and sent to `punkray --serve --api`, which
    // stays between renders. When the command line and the world (the text
    // from WorldBegin, plus the Integrator, Accelerator and Option lines) are
    // those of the last render, only the view (film, sampler, filter,
    // camera) is sent again and pbrt rebinds its world (patch 63's camera
    // path). colorSpace: the ColorSpace the text names. False: this build has
    // no scene API (HaveSceneApi) or pbrt didn't start.
    // chunks (SCENEAPI step 13): the world as per-prim chunks (sceneText's
    // world, the text after WorldBegin, in pieces); only those that changed
    // are sent (punkray::ChunkScene) and pbrt keeps the rest of its world.
    bool StartApi(const std::string &pbrtExe, const std::string &sceneText,
                  const std::string &colorSpace, const std::string &outputPfm,
                  const std::string &logFile, int width, int height, int nThreads,
                  const std::vector<std::string> &extraArgs, bool warmSpare,
                  const std::vector<SessionChunk> *chunks = nullptr);
    static bool HaveSceneApi();

    // Stop the running render, if any (a persistent pbrt is asked to stop
    // and kept; one that doesn't answer within 2 s is killed).
    void Stop();

    // Copy the latest RGB image (top-down rows, 3 floats per pixel) if it
    // changed since *version. Returns true if out was written.
    // depth, if not null, gets pbrt camera-space z per pixel (+inf for no
    // hit), or is cleared when pbrt hasn't sent depth.
    // primIds/instanceIds, if not null, get the ids of the nearest hit per
    // pixel (-1 for none, as float values), or are cleared when pbrt hasn't
    // sent them.
    // alpha, if not null, gets pbrt's coverage per pixel in [0, 1], or is
    // cleared when pbrt hasn't sent it.
    bool Snapshot(std::vector<float> *out, int *width, int *height,
                  uint64_t *version, std::vector<float> *depth = nullptr,
                  std::vector<float> *primIds = nullptr,
                  std::vector<float> *instanceIds = nullptr,
                  std::vector<float> *alpha = nullptr) const;

    // GPUPLAN L15.1: the AOV channels pbrt sent ("P.0", "P.1"... one float
    // per pixel, top-down), as of the last Snapshot that returned true.
    void SnapshotAovs(std::map<std::string, std::vector<float>> *aovs) const;

    // True once the current pbrt process has exited (and its final image,
    // if any, has been loaded).
    bool IsFinished() const { return _finished.load(); }
    bool Failed() const { return _failed.load(); }
    bool IsRunning() const { return !_finished.load(); }

    // Seconds since the render started; stops when it is seen finished.
    double ElapsedSeconds() const;
    const std::string &LogFile() const { return _logFile; }

    // GPUPLAN L11.1: what pbrt reported with --display-stats for the current
    // render ("stage", "progress" 0..1, "progress_elapsed", ...).
    std::map<std::string, std::string> Stats() const;
    // Seconds from start to the first image tile of this render; < 0 before.
    double TimeToFirstPixel() const { return _firstPixel.load(); }
    // The pbrt process's resident memory now and its peak (bytes; the last
    // values seen once it has exited). False when never measured.
    bool Memory(size_t *current, size_t *peak) const;

private:
    // A pbrt process: fd is our end of its stdin socket (-1: started with the
    // scene on its command line, done when it exits); key, its command line.
    struct Proc {
        pid_t pid = 0;
        int fd = -1;
        std::string key, log;
        bool api = false;  // `--serve --api`; once connected its fd is the API's
        // PERFPLAN P1.8: pbrt in this process (libpunkray.so on _inprocThread;
        // pid is ours, nothing to kill or reap).
        bool inproc = false;
    };

    // Starts pbrt with args; stdinFd (or /dev/null when < 0) as stdin and
    // stdout/stderr to logFile. Returns the pid, or 0.
    pid_t _Spawn(const std::vector<std::string> &args, int stdinFd,
                 const std::string &logFile);
    // Starts `args --serve --persistent` (api: `args --serve --api`) with a
    // socket on stdin.
    Proc _SpawnServe(const std::vector<std::string> &args, const std::string &key,
                     const std::string &logFile, bool api = false);
    // PERFPLAN P1.8 (PUNKRAY_IN_PROCESS=1): the API server as libpunkray.so
    // in this process, on _inprocThread, instead of a `--serve --api` child.
    static bool _InProcess();
    Proc _StartInProcess(const std::vector<std::string> &args, const std::string &key,
                         const std::string &logFile);
    std::thread _inprocThread;
    // Clears the image buffers for a render of width x height.
    void _ResetImage(int width, int height, const std::string &outputPfm);
    void _StopApi();
    // Kills p (the active process: its API connection closes first).
    void _Kill(Proc *p);
    bool _Send(const Proc &p, const std::string &line);
    // Waits up to timeout seconds for a reply from the active process that
    // starts with one of prefixes; "" on timeout or when it exits.
    std::string _WaitReply(const std::vector<std::string> &prefixes, double timeout);
    void _ReportFailure(int status);
    void _HandleReply(const std::string &line);
    void _ServerLoop();
    void _HandleMessage(const std::vector<uint8_t> &msg);
    void _Reap(bool block);
    bool _LoadPfm(const std::string &path);

    int _listenFd = -1;
    int _port = 0;
    std::thread _thread;
    std::atomic<bool> _quit{false};

    mutable std::mutex _imageMutex;
    std::vector<float> _image;
    std::vector<float> _depth, _primIds, _instanceIds, _alpha;
    bool _hasDepth = false, _hasIds = false, _hasAlpha = false;
    // GPUPLAN L15.1: pbrt's "aov:<name>.<i>" channels, by "<name>.<i>"
    std::map<std::string, std::vector<float>> _aovs;
    int _width = 0, _height = 0;
    uint64_t _version = 0;
    bool _hasData = false;  // got pixels from the current render
    std::string _displayTitle;  // the current render's film file (display title)

    std::mutex _procMutex;
    Proc _active, _spare;
    std::atomic<pid_t> _pid{0};
    std::atomic<bool> _finished{true};
    std::atomic<bool> _failed{false};
    std::string _outputPfm, _logFile;
    double _startTime = 0;
    mutable std::atomic<double> _endTime{0};
    std::atomic<double> _firstPixel{-1};
    int _spareCount = 0;

    // GPUPLAN L11.1: stats from pbrt (directive 100), reset per render.
    mutable std::mutex _statsMutex;
    std::map<std::string, std::string> _stats;
    mutable size_t _memCurrent = 0, _memPeak = 0;
    void _ResetStats();

    // The scene API connection to the active process (StartApi).
    struct Api;
    std::unique_ptr<Api> _api;
    // Set by the API's reader thread when a render ends: 1 done, 2 stopped,
    // 3 failed; _ServerLoop takes the last pixels and the image then.
    std::atomic<int> _apiEnd{0};
    void _DropApi();

    // Lines the active process wrote on its socket (read by _ServerLoop).
    std::mutex _replyMutex;
    std::condition_variable _replyCondition;
    std::deque<std::string> _replies;
    std::string _replyBuffer;
};

} // namespace punkray

#endif
