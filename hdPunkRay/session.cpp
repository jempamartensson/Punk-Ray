// Copyright 2026 Jens Mårtensson. Part of Punk Ray (HdPunkRay).
// SPDX-License-Identifier: Apache-2.0

#include "session.h"
#include "env.h"
#include <algorithm>
#include <limits>
#include <sstream>

#ifdef PUNKRAY_SCENE_API
#include <pbrt/punkraybuilder.h>
#include <pbrt/punkrayclient.h>
#endif

#include <arpa/inet.h>
#include <chrono>
#include <dlfcn.h>
#include <cstdio>
#include <cstdlib>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

namespace punkray {

static double _Now()
{
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

static std::atomic<double> timingStart{0};

bool TimingOn()
{
    static const bool on = getenv("PUNKRAY_TIMING") && std::string(getenv("PUNKRAY_TIMING")) == "1";
    return on;
}

void TimingMark()
{
    timingStart = _Now();
}

void TimingNote(const std::string &what)
{
    if (TimingOn())
        fprintf(stderr, "punkray timing: %6.3f s  %s\n", _Now() - timingStart.load(),
                what.c_str());
}

// SCENEAPI.md step 4b: the scene API connection (StartApi, below).
#ifdef PUNKRAY_SCENE_API

namespace {

// The render's end, from the API connection's reader thread (pixels come
// over the display connection as before; the final image from the film's
// file).
class EndSink : public punkray::ImageSink {
public:
    EndSink(std::atomic<int> *end, std::string log) : _end(end), _log(std::move(log)) {}
    void Begin(const punkray::FilmLayout &) override { _stopped = false; }
    void Progress(const punkray::RenderProgress &p) override
    {
        if (p.stage == "Stopped")
            _stopped = true;
    }
    void Message(punkray::LogLevel level, std::string_view text) override
    {
        if (FILE *f = fopen(_log.c_str(), "ab")) {
            fprintf(f, "%s%.*s\n",
                    level == punkray::LogLevel::Error     ? "Error: "
                    : level == punkray::LogLevel::Warning ? "Warning: "
                                                          : "",
                    int(text.size()), text.data());
            fclose(f);
        }
    }
    void End(const punkray::Status &s) override
    {
        if (!s.ok)
            Message(punkray::LogLevel::Error, s.message);
        _end->store(!s.ok ? 3 : _stopped ? 2 : 1);
    }

private:
    std::atomic<int> *_end;
    std::string _log;
    std::atomic<bool> _stopped{false};
};

} // namespace

struct PbrtSession::Api {
    std::unique_ptr<EndSink> sink;  // (outlives the connection's reader)
    std::unique_ptr<punkray::RemoteScene> scene;
    // The scene text sent: the whole first time, then the view while the
    // world stays the same.
    std::unique_ptr<punkray::TextScene> text;
    // SCENEAPI step 13: the world as chunks (instead of text), after the
    // first chunked render of this process.
    std::unique_ptr<punkray::ChunkScene> chunks;
    // Commit (pbrt builds the world: seconds) and Render, off the host's
    // thread. Joined after the process is killed (a Commit waiting for it
    // returns then).
    std::thread worker;
    // A Stop before the Render record is sent: pbrt ignores a Stop with no
    // render running, so the worker doesn't start it. (The mutex orders the
    // flag and the two records.)
    std::mutex renderMutex;
    bool stopRequested = false;
    ~Api()
    {
        if (worker.joinable())
            worker.join();
    }
};

#else

struct PbrtSession::Api {};

#endif  // PUNKRAY_SCENE_API

PbrtSession::PbrtSession()
{
    _listenFd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (_listenFd < 0) {
        perror("hdPunkRay: socket");
        return;
    }
    int one = 1;
    setsockopt(_listenFd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(_listenFd, (sockaddr *)&addr, sizeof(addr)) != 0 ||
        listen(_listenFd, 4) != 0) {
        perror("hdPunkRay: bind/listen");
        close(_listenFd);
        _listenFd = -1;
        return;
    }
    socklen_t len = sizeof(addr);
    getsockname(_listenFd, (sockaddr *)&addr, &len);
    _port = ntohs(addr.sin_port);
    _thread = std::thread([this]() { _ServerLoop(); });
}

PbrtSession::~PbrtSession()
{
    Stop();
    {
        std::lock_guard<std::mutex> lock(_procMutex);
        _Kill(&_active);
        _Kill(&_spare);
        _pid = 0;
    }
    _quit = true;
    if (_thread.joinable())
        _thread.join();
    if (_listenFd >= 0)
        close(_listenFd);
}

double PbrtSession::ElapsedSeconds() const
{
    if (_startTime <= 0)
        return 0.0;
    if (_finished.load() && _endTime.load() == 0)
        _endTime = _Now();
    const double end = _endTime.load();
    return (end > 0 ? end : _Now()) - _startTime;
}

void PbrtSession::_ResetStats()
{
    std::lock_guard<std::mutex> lock(_statsMutex);
    _stats.clear();
    _endTime = 0;
    _firstPixel = -1;
}

std::map<std::string, std::string> PbrtSession::Stats() const
{
    std::lock_guard<std::mutex> lock(_statsMutex);
    return _stats;
}

bool PbrtSession::Memory(size_t *current, size_t *peak) const
{
    std::lock_guard<std::mutex> lock(_statsMutex);
    const pid_t pid = _pid.load();
    if (pid > 0) {
        // VmRSS/VmHWM in kB; a finished process keeps the last values.
        if (FILE *f = fopen(("/proc/" + std::to_string(pid) + "/status").c_str(), "r")) {
            char line[256];
            size_t kb;
            while (fgets(line, sizeof(line), f)) {
                if (sscanf(line, "VmRSS: %zu kB", &kb) == 1)
                    _memCurrent = kb * 1024;
                else if (sscanf(line, "VmHWM: %zu kB", &kb) == 1)
                    _memPeak = std::max(_memPeak, kb * 1024);
            }
            fclose(f);
        }
    }
    *current = _memCurrent;
    *peak = _memPeak;
    return _memPeak > 0;
}

pid_t PbrtSession::_Spawn(const std::vector<std::string> &args, int stdinFd,
                          const std::string &logFile)
{
    std::vector<char *> argv;
    for (auto &a : args)
        argv.push_back(const_cast<char *>(a.c_str()));
    argv.push_back(nullptr);

    // Environment: the host's library path (Houdini/Blender bundled libs) must
    // not leak into pbrt, which links the system OpenEXR.
    std::vector<std::string> envs;
    for (char **e = environ; e && *e; ++e) {
        if (strncmp(*e, "LD_LIBRARY_PATH=", 16) == 0 ||
            strncmp(*e, "LD_PRELOAD=", 11) == 0 ||
            strncmp(*e, "PBRT_PARENT_PID=", 16) == 0)
            continue;
        envs.emplace_back(*e);
    }
    envs.push_back("PBRT_PARENT_PID=" + std::to_string(getpid()));
    std::vector<char *> envp;
    for (auto &e : envs)
        envp.push_back(const_cast<char *>(e.c_str()));
    envp.push_back(nullptr);

    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, logFile.c_str(),
                                     O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    if (stdinFd >= 0)
        posix_spawn_file_actions_adddup2(&fa, stdinFd, 0);
    else
        posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);

    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    // Reset signal mask and default handlers so pbrt can be killed cleanly.
    sigset_t none, all;
    sigemptyset(&none);
    sigfillset(&all);
    posix_spawnattr_setsigmask(&attr, &none);
    posix_spawnattr_setsigdefault(&attr, &all);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);

    pid_t pid = 0;
    int rc = posix_spawn(&pid, args[0].c_str(), &fa, &attr, argv.data(), envp.data());
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&attr);
    if (rc != 0) {
        fprintf(stderr, "hdPunkRay: failed to start %s: %s\n", args[0].c_str(), strerror(rc));
        return 0;
    }
    return pid;
}

PbrtSession::Proc PbrtSession::_SpawnServe(const std::vector<std::string> &args,
                                           const std::string &key,
                                           const std::string &logFile, bool api)
{
    if (api && _InProcess())
        return _StartInProcess(args, key, logFile);
    Proc p;
    int fds[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) != 0)
        return p;
    std::vector<std::string> serveArgs = args;
    serveArgs.push_back("--serve");
    serveArgs.push_back(api ? "--api" : "--persistent");
    p.pid = _Spawn(serveArgs, fds[1], logFile);
    close(fds[1]);
    if (p.pid <= 0) {
        close(fds[0]);
        p.pid = 0;
        return p;
    }
    p.fd = fds[0];
    p.key = key;
    p.log = logFile;
    p.api = api;
    return p;
}

// PERFPLAN P10.6: the build-product cache the scene API server reads and
// writes (diced meshes, large BVHs, HIPRT geometries, dome images): repeated
// renders and restarts skip those builds. PUNKRAY_PRODUCT_CACHE: its
// directory ("0": off; default $XDG_CACHE_HOME or ~/.cache, then
// punkray/products), shared by every session and husk; PUNKRAY_PRODUCT_CACHE_GB
// its cap (default 20; least recently used products go first).
static void AddProductCacheArgs(std::vector<std::string> *args)
{
    std::string dir = HdPunkRay_Getenv("PRODUCT_CACHE");
    if (dir == "0")
        return;
    if (dir.empty()) {
        const char *xdg = getenv("XDG_CACHE_HOME");
        const char *home = getenv("HOME");
        if (xdg && *xdg)
            dir = std::string(xdg) + "/punkray/products";
        else if (home && *home)
            dir = std::string(home) + "/.cache/punkray/products";
        else
            return;
    }
    args->push_back("--product-cache");
    args->push_back(dir);
    const std::string gb = HdPunkRay_Getenv("PRODUCT_CACHE_GB");
    if (!gb.empty()) {
        char *end = nullptr;
        const long n = strtol(gb.c_str(), &end, 10);
        if (end && !*end && n >= 0) {
            args->push_back("--product-cache-max-gb");
            args->push_back(std::to_string(n));
        } else
            fprintf(stderr, "Punk Ray: PUNKRAY_PRODUCT_CACHE_GB=%s is not a number of GB\n",
                    gb.c_str());
    }
}

// PERFPLAN P2: image textures through tile files (pbrt patch 137: the pyramid
// written once, memory-mapped by later loads; bit-identical). PUNKRAY_TILED_TEXTURES:
// the directory ("0": off; default $XDG_CACHE_HOME or ~/.cache, then
// punkray/tiles), shared by every session and husk; pbrt reads
// PUNKRAY_TILED_TEXTURES_MB, its cap (default 20480). CPU runs only (pbrt ignores
// it on the GPU).
static void AddTiledTextureArgs(std::vector<std::string> *args)
{
    const std::string dir = HdPunkRay_Getenv("TILED_TEXTURES");
    args->push_back("--tiled-textures");
    args->push_back(dir.empty() ? "1" : dir);
}

// PERFPLAN P1.8: whether the scene API server runs in this process
// (PUNKRAY_IN_PROCESS=1, or the library's path). Never inside Houdini's
// interactive application: a renderer crash would take the session down.
bool PbrtSession::_InProcess()
{
    static const bool on = []() {
        const char *e = getenv("PUNKRAY_IN_PROCESS");
        if (!e || !*e || std::string(e) == "0")
            return false;
        char exe[4096];
        const ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
        std::string name = n > 0 ? std::string(exe, size_t(n)) : std::string();
        name = name.substr(name.find_last_of('/') + 1);
        for (const char *app : {"houdini", "houdinifx", "houdinicore", "happrentice", "hindie",
                                "hescape"})
            if (name == app) {
                fprintf(stderr, "hdPunkRay: PUNKRAY_IN_PROCESS is ignored in %s (pbrt runs "
                                "as a child process here).\n", app);
                return false;
            }
        return true;
    }();
    return on;
}

PbrtSession::Proc PbrtSession::_StartInProcess(const std::vector<std::string> &args,
                                               const std::string &key,
                                               const std::string &logFile)
{
    using ServeFn = int (*)(const char *const *, int);
    using VersionFn = int (*)();
    // The library: PUNKRAY_IN_PROCESS's path, or lib<executable>.so next to
    // the executable (libpunkray.so, libpunkray-hip.so). Loaded once, kept.
    static std::mutex loadMutex;
    static std::map<std::string, ServeFn> loaded;
    const std::string env = getenv("PUNKRAY_IN_PROCESS");
    const std::string &exe = args[0];
    const size_t slash = exe.find_last_of('/');
    const std::string lib = env.find('/') != std::string::npos
                                ? env
                                : (slash == std::string::npos ? std::string("./")
                                                              : exe.substr(0, slash + 1)) +
                                      "lib" + exe.substr(slash + 1) + ".so";
    Proc p;
    // Its output: the host's stdout and stderr; the log gets the API's messages.
    if (FILE *f = fopen(logFile.c_str(), "wb"))
        fclose(f);
    auto failed = [&](const std::string &why) {
        fprintf(stderr, "hdPunkRay: in-process pbrt: %s\n", why.c_str());
        if (FILE *f = fopen(logFile.c_str(), "ab")) {
            fprintf(f, "Error: in-process pbrt: %s\n", why.c_str());
            fclose(f);
        }
        return Proc();
    };
    ServeFn serve = nullptr;
    {
        std::lock_guard<std::mutex> lock(loadMutex);
        auto it = loaded.find(lib);
        if (it != loaded.end())
            serve = it->second;
        else {
            void *h = dlopen(lib.c_str(), RTLD_NOW | RTLD_LOCAL);
            if (!h)
                return failed(dlerror());
            auto version = (VersionFn)dlsym(h, "punkray_inproc_version");
            serve = (ServeFn)dlsym(h, "punkray_inproc_serve");
            if (!version || !serve || version() != 1)
                return failed(lib + ": not a libpunkray of interface version 1");
            loaded[lib] = serve;
        }
    }
    if (_inprocThread.joinable())
        _inprocThread.join();  // the last one's server (its connection is closed)
    int fds[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) != 0)
        return failed(strerror(errno));
    std::vector<std::string> serveArgs = args;
    serveArgs.push_back("--serve");
    serveArgs.push_back("--api");
    const int serverFd = fds[1];
    _inprocThread = std::thread([serve, serveArgs, serverFd, logFile]() {
        std::vector<const char *> argv;
        for (const std::string &a : serveArgs)
            argv.push_back(a.c_str());
        argv.push_back(nullptr);
        const int rc = serve(argv.data(), serverFd);
        close(serverFd);
        if (rc != 0)
            if (FILE *f = fopen(logFile.c_str(), "ab")) {
                fprintf(f, "Error: in-process pbrt: %s\n",
                        rc == 2 ? "pbrt runs in this process with other options (device, "
                                  "threads); restart the host for these"
                                : rc == 3 ? "another render session uses pbrt in this process"
                                          : "malformed scene API stream");
                fclose(f);
            }
    });
    p.pid = getpid();
    p.fd = fds[0];
    p.key = key;
    p.log = logFile;
    p.api = true;
    p.inproc = true;
    return p;
}

void PbrtSession::_Kill(Proc *p)
{
    if (p->inproc) {
        // The connection closes (after a Commit in flight returns): the
        // server stops its render and returns.
        if (p == &_active)
            _DropApi();
        if (p->fd >= 0)
            close(p->fd);
        if (_inprocThread.joinable())
            _inprocThread.join();
        *p = Proc();
        return;
    }
    if (p->pid > 0) {
        kill(p->pid, SIGKILL);
        int status = 0;
        waitpid(p->pid, &status, 0);
    }
    // The API connection after the process: a Commit waiting for it returns.
    if (p == &_active)
        _DropApi();
    if (p->fd >= 0)
        close(p->fd);
    *p = Proc();
}


bool PbrtSession::_Send(const Proc &p, const std::string &line)
{
    const std::string l = line + "\n";
    return p.fd >= 0 && send(p.fd, l.data(), l.size(), MSG_NOSIGNAL) == (ssize_t)l.size();
}

std::string PbrtSession::_WaitReply(const std::vector<std::string> &prefixes, double timeout)
{
    const double end = _Now() + timeout;
    std::unique_lock<std::mutex> lock(_replyMutex);
    while (true) {
        while (!_replies.empty()) {
            std::string r = _replies.front();
            _replies.pop_front();
            for (const std::string &pre : prefixes)
                if (r.compare(0, pre.size(), pre) == 0)
                    return r;
        }
        if (_Now() >= end || _quit)
            return {};
        if (_active.pid <= 0)
            return {};  // it exited (_Reap)
        _replyCondition.wait_for(lock, std::chrono::milliseconds(10));
    }
}

bool PbrtSession::Start(const std::string &pbrtExe, const std::string &sceneFile,
                        const std::string &outputPfm, const std::string &logFile,
                        int width, int height, int nThreads,
                        const std::vector<std::string> &extraArgs, bool persistent,
                        bool warmSpare)
{
    Stop();
    if (_listenFd < 0)
        return false;
    _ResetImage(width, height, outputPfm);
    _outputPfm = outputPfm;
    _logFile = logFile;
    unlink(outputPfm.c_str());

    std::string display = "127.0.0.1:" + std::to_string(_port);
    std::vector<std::string> args = {pbrtExe, "--display-server", display,
                                     "--display-stats"};
    if (nThreads > 0) {
        args.push_back("--nthreads");
        args.push_back(std::to_string(nThreads));
    }
    for (const std::string &a : extraArgs)
        args.push_back(a);
    AddTiledTextureArgs(&args);
    std::string key;
    for (const std::string &a : args)
        key += a + '\n';
    const std::string logDir = logFile.substr(0, logFile.find_last_of('/'));
    const std::string renderLine = "render\t" + logFile + "\t" + sceneFile;

    std::unique_lock<std::mutex> lock(_procMutex);
    if (!persistent || !warmSpare || _spare.key != key)
        _Kill(&_spare);
    if (_active.pid > 0 && (!persistent || _active.fd < 0 || _active.key != key))
        _Kill(&_active);

    // GPUPLAN L4 B: the persistent pbrt keeps its world for a camera-only change.
    if (_active.pid > 0) {
        {
            std::lock_guard<std::mutex> rl(_replyMutex);
            _replies.clear();
        }
        if (FILE *f = fopen(logFile.c_str(), "wb"))  // pbrt appends this render's log
            fclose(f);
        bool sent = _Send(_active, renderLine);
        lock.unlock();
        std::string r = sent ? _WaitReply({"accepted", "declined"}, 5.0) : "";
        lock.lock();
        if (r == "accepted" && _active.pid > 0) {
            _failed = false;
            _ResetStats();
            _startTime = _Now();
            _pid = _active.pid;
            _finished = false;
            return true;
        }
        // Declined (it exits) or no answer: a new process takes the scene.
        _Kill(&_active);
        _pid = 0;
        _finished = true;
    }

    if (persistent) {
        bool took = false;
        if (warmSpare && _spare.pid > 0) {
            int status = 0;
            if (waitpid(_spare.pid, &status, WNOHANG) == 0) {
                // The render's log starts with what the spare printed while
                // starting (the GPU line the render stats read).
                FILE *in = fopen(_spare.log.c_str(), "rb");
                FILE *out = fopen(logFile.c_str(), "wb");
                if (in && out) {
                    char buf[8192];
                    size_t n;
                    while ((n = fread(buf, 1, sizeof(buf), in)) > 0)
                        fwrite(buf, 1, n, out);
                }
                if (in)
                    fclose(in);
                if (out)
                    fclose(out);
                unlink(_spare.log.c_str());
                _active = _spare;
                _active.log = logFile;
                _spare = Proc();
                took = true;
            } else {
                _spare.pid = 0;  // it died (now reaped)
                _Kill(&_spare);
            }
        }
        if (!took)
            _active = _SpawnServe(args, key, logFile);
        _replyBuffer.clear();
        {
            std::lock_guard<std::mutex> rl(_replyMutex);
            _replies.clear();
        }
        if (_active.pid > 0 && !_Send(_active, renderLine))
            _Kill(&_active);
    } else {
        std::vector<std::string> coldArgs = args;
        coldArgs.push_back(sceneFile);
        _active.pid = _Spawn(coldArgs, -1, logFile);
        _active.key = key;
        _active.log = logFile;
    }
    if (_active.pid <= 0) {
        _active = Proc();
        _failed = true;
        _finished = true;
        return false;
    }
    _failed = false;
    _finished = false;
    _ResetStats();
    {
        std::lock_guard<std::mutex> sl(_statsMutex);
        _memCurrent = _memPeak = 0;  // a new process
    }
    _startTime = _Now();
    _pid = _active.pid;
    // L4 A: the next process starts initializing now.
    if (persistent && warmSpare && _spare.pid <= 0)
        _spare = _SpawnServe(args, key,
                             logDir + "/pbrt_spare_" + std::to_string(++_spareCount) + ".log");
    return true;
}

void PbrtSession::_ResetImage(int width, int height, const std::string &outputPfm)
{
    std::lock_guard<std::mutex> lock(_imageMutex);
    _width = width;
    _height = height;
    _image.assign(size_t(width) * height * 3, 0.f);
    _depth.assign(size_t(width) * height, std::numeric_limits<float>::infinity());
    _primIds.assign(size_t(width) * height, -1.f);
    _instanceIds.assign(size_t(width) * height, -1.f);
    _alpha.assign(size_t(width) * height, 0.f);  // nothing hit until pbrt says so
    _hasData = false;
    _hasDepth = false;
    _hasIds = false;
    _hasAlpha = false;
    _aovs.clear();
    _displayTitle = outputPfm;
}

void PbrtSession::Stop()
{
    std::unique_lock<std::mutex> lock(_procMutex);
    if (_active.pid > 0 && !_finished.load()) {
        if (_active.api && _api) {
            // The API's Stop: pbrt stops between tiles/passes; the end comes
            // back through _apiEnd (read by _ServerLoop).
            _StopApi();
            lock.unlock();
            const double end = _Now() + 2.0;
            while (!_finished.load() && _Now() < end)
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            lock.lock();
            // PERFPLAN P1.8: pbrt in this process can't be killed; it is
            // still committing (the worker won't start its render), and the
            // next StartApi waits for that.
            if (!_finished.load() && !_active.inproc)
                _Kill(&_active);
        } else if (_active.fd >= 0) {
            // A persistent pbrt stops between tiles/passes and keeps its world.
            bool sent = _Send(_active, "stop");
            lock.unlock();
            std::string r = sent ? _WaitReply({"done"}, 2.0) : "";
            lock.lock();
            if (r.empty())
                _Kill(&_active);
        } else
            _Kill(&_active);
    }
    _finished = true;
}

void PbrtSession::_ReportFailure(int status)
{
    _failed = true;
    fprintf(stderr, "hdPunkRay: pbrt failed (status %d); see %s\n", status, _logFile.c_str());
    // Echo the end of the log so the error shows up in the host console.
    if (FILE *f = fopen(_logFile.c_str(), "rb")) {
        fseek(f, 0, SEEK_END);
        long size = ftell(f);
        fseek(f, size > 2000 ? size - 2000 : 0, SEEK_SET);
        char buf[2001];
        size_t n = fread(buf, 1, 2000, f);
        buf[n] = 0;
        fprintf(stderr, "%s\n", buf);
        fclose(f);
    }
}

// A line from the active (serve) process: "done<TAB>ok" brings the image.
void PbrtSession::_HandleReply(const std::string &line)
{
    if (line.compare(0, 5, "done\t") == 0 && !_finished.load()) {
        if (line == "done\tok" && !_LoadPfm(_outputPfm))
            _ReportFailure(0);
        _finished = true;
    }
    std::lock_guard<std::mutex> lock(_replyMutex);
    _replies.push_back(line);
    _replyCondition.notify_all();
}

void PbrtSession::_Reap(bool block)
{
    std::lock_guard<std::mutex> lock(_procMutex);
    pid_t pid = _active.pid;
    if (pid <= 0 || _active.inproc)
        return;
    int status = 0;
    pid_t r = waitpid(pid, &status, block ? 0 : WNOHANG);
    if (r != pid)
        return;
    _active.pid = 0;  // reaped
    const bool serve = _active.fd >= 0 || _active.api;
    _Kill(&_active);
    _pid = 0;
    {
        std::lock_guard<std::mutex> rl(_replyMutex);
        _replyCondition.notify_all();
    }
    if (_finished.load())
        return;  // a persistent pbrt that declined, or was stopped
    bool ok = !serve && WIFEXITED(status) && WEXITSTATUS(status) == 0;
    if (ok)
        ok = _LoadPfm(_outputPfm);
    if (!ok)
        _ReportFailure(status);
    _finished = true;
}

bool PbrtSession::_LoadPfm(const std::string &path)
{
    FILE *f = fopen(path.c_str(), "rb");
    if (!f)
        return false;
    char magic[3] = {0};
    int w = 0, h = 0;
    float scale = 0;
    bool ok = fscanf(f, "%2s %d %d %f", magic, &w, &h, &scale) == 4 &&
              strcmp(magic, "PF") == 0 && w > 0 && h > 0;
    if (ok)
        fgetc(f);  // single whitespace after header
    std::vector<float> data;
    if (ok) {
        data.resize(size_t(w) * h * 3);
        ok = fread(data.data(), sizeof(float), data.size(), f) == data.size();
    }
    fclose(f);
    if (!ok)
        return false;
    if (scale > 0) {  // big endian
        for (float &v : data) {
            uint32_t u;
            memcpy(&u, &v, 4);
            u = __builtin_bswap32(u);
            memcpy(&v, &u, 4);
        }
    }
    std::lock_guard<std::mutex> lock(_imageMutex);
    if (w != _width || h != _height)
        return false;
    // PFM rows go bottom to top.
    for (int y = 0; y < h; ++y)
        memcpy(&_image[size_t(y) * w * 3], &data[size_t(h - 1 - y) * w * 3],
               sizeof(float) * w * 3);
    _hasData = true;
    ++_version;
    return true;
}

bool PbrtSession::Snapshot(std::vector<float> *out, int *width, int *height,
                           uint64_t *version, std::vector<float> *depth,
                           std::vector<float> *primIds,
                           std::vector<float> *instanceIds,
                           std::vector<float> *alpha) const
{
    std::lock_guard<std::mutex> lock(_imageMutex);
    if (!_hasData || *version == _version)
        return false;
    *out = _image;
    if (depth) {
        if (_hasDepth)
            *depth = _depth;
        else
            depth->clear();
    }
    if (primIds) {
        if (_hasIds)
            *primIds = _primIds;
        else
            primIds->clear();
    }
    if (instanceIds) {
        if (_hasIds)
            *instanceIds = _instanceIds;
        else
            instanceIds->clear();
    }
    if (alpha) {
        if (_hasAlpha)
            *alpha = _alpha;
        else
            alpha->clear();
    }
    *width = _width;
    *height = _height;
    *version = _version;
    return true;
}

void PbrtSession::SnapshotAovs(std::map<std::string, std::vector<float>> *aovs) const
{
    std::lock_guard<std::mutex> lock(_imageMutex);
    *aovs = _aovs;
}

// --- display server -------------------------------------------------------

static bool _ReadString(const uint8_t *&p, const uint8_t *end, std::string *s)
{
    const uint8_t *z = (const uint8_t *)memchr(p, 0, end - p);
    if (!z)
        return false;
    s->assign((const char *)p, z - p);
    p = z + 1;
    return true;
}

template <typename T>
static bool _Read(const uint8_t *&p, const uint8_t *end, T *v)
{
    if (end - p < (ptrdiff_t)sizeof(T))
        return false;
    memcpy(v, p, sizeof(T));
    p += sizeof(T);
    return true;
}

void PbrtSession::_HandleMessage(const std::vector<uint8_t> &msg)
{
    const uint8_t *p = msg.data() + 4, *end = msg.data() + msg.size();
    uint8_t type = 0, grab = 0;
    if (!_Read(p, end, &type))
        return;
    if (type == 100) {  // Punk Ray stats (GPUPLAN L11.1): "pid" first
        std::vector<std::string> f;
        std::string s;
        while (_ReadString(p, end, &s))
            f.push_back(s);
        if (f.size() < 2 || f[0] != "pid" || (pid_t)atoi(f[1].c_str()) != _pid.load() ||
            _finished.load())
            return;
        std::lock_guard<std::mutex> lock(_statsMutex);
        for (size_t i = 2; i + 1 < f.size(); i += 2)
            _stats[f[i]] = f[i + 1];
        return;
    }
    if (type != 3 /* UpdateImage */)
        return;
    std::string title, channel;
    if (!_Read(p, end, &grab) || !_ReadString(p, end, &title) ||
        !_ReadString(p, end, &channel))
        return;
    // Title is "<film filename> (<pid>)": ignore stale processes.
    size_t open = title.rfind('(');
    if (open == std::string::npos)
        return;
    pid_t pid = (pid_t)atoi(title.c_str() + open + 1);
    if (pid != _pid.load() || _finished.load())
        return;
    {
        // A persistent pbrt keeps its pid: the film file names the render.
        std::lock_guard<std::mutex> lock(_imageMutex);
        if (title.compare(0, _displayTitle.size(), _displayTitle) != 0)
            return;
    }
    int c = channel == "R"   ? 0
            : channel == "G" ? 1
            : channel == "B" ? 2
            : channel == "Z" ? 3
            : channel == "primId"     ? 4
            : channel == "instanceId" ? 5
            : channel == "A"          ? 6
            : channel.compare(0, 4, "aov:") == 0 ? 7
                                      : -1;
    if (c < 0)
        return;
    int x, y, w, h;
    if (!_Read(p, end, &x) || !_Read(p, end, &y) || !_Read(p, end, &w) ||
        !_Read(p, end, &h))
        return;
    if ((size_t)(end - p) < size_t(w) * h * sizeof(float))
        return;
    if (_firstPixel.load() < 0) {
        _firstPixel = ElapsedSeconds();
        TimingNote("first pixels");
    }
    std::lock_guard<std::mutex> lock(_imageMutex);
    if (x < 0 || y < 0 || x + w > _width || y + h > _height)
        return;
    std::vector<float> *aov = nullptr;
    if (c == 7) {
        aov = &_aovs[channel.substr(4)];
        if (aov->size() != size_t(_width) * _height)
            aov->assign(size_t(_width) * _height, 0.f);
    }
    const float *v = (const float *)p;  // may be unaligned; copy per value
    for (int j = 0; j < h; ++j)
        for (int i = 0; i < w; ++i) {
            float f;
            memcpy(&f, (const uint8_t *)v + (size_t(j) * w + i) * 4, 4);
            const size_t pix = size_t(y + j) * _width + (x + i);
            if (c == 3)
                _depth[pix] = f;
            else if (c == 4)
                _primIds[pix] = f;
            else if (c == 5)
                _instanceIds[pix] = f;
            else if (c == 6)
                _alpha[pix] = f;
            else if (c == 7)
                (*aov)[pix] = f;
            else
                _image[pix * 3 + c] = f;
        }
    if (c >= 3) {
        if (c == 3)
            _hasDepth = true;
        else if (c == 6)
            _hasAlpha = true;
        else if (c == 4 || c == 5)
            _hasIds = true;
        return;  // the RGB channels bump the version
    }
    _hasData = true;
    ++_version;
}

void PbrtSession::_ServerLoop()
{
    int conn = -1;
    std::vector<uint8_t> buf;
    // Reads what the display connection has (all of it, up to EOF or EAGAIN,
    // with drain).
    auto readDisplay = [&](bool drain) {
        while (conn >= 0) {
            uint8_t tmp[1 << 16];
            ssize_t got = recv(conn, tmp, sizeof(tmp), drain ? MSG_DONTWAIT : 0);
            if (got < 0 && drain && (errno == EAGAIN || errno == EWOULDBLOCK))
                return;
            if (got <= 0) {
                close(conn);
                conn = -1;
                buf.clear();
                return;
            }
            buf.insert(buf.end(), tmp, tmp + got);
            size_t off = 0;
            while (buf.size() - off >= 4) {
                int32_t len;
                memcpy(&len, &buf[off], 4);
                if (len < 5 || len > (1 << 28)) {  // garbage: drop connection
                    close(conn);
                    conn = -1;
                    off = buf.size();
                    break;
                }
                if (buf.size() - off < (size_t)len)
                    break;
                std::vector<uint8_t> msg(buf.begin() + off, buf.begin() + off + len);
                _HandleMessage(msg);
                off += len;
            }
            if (conn >= 0)
                buf.erase(buf.begin(), buf.begin() + std::min(off, buf.size()));
            if (!drain)
                return;
        }
    };
    while (!_quit) {
        int ctrl;
        {
            std::lock_guard<std::mutex> lock(_procMutex);
            ctrl = _active.fd;
        }
        pollfd fds[3];
        int n = 0, connIndex = -1, ctrlIndex = -1;
        fds[n++] = {_listenFd, POLLIN, 0};
        if (conn >= 0) {
            connIndex = n;
            fds[n++] = {conn, POLLIN, 0};
        }
        if (ctrl >= 0) {
            ctrlIndex = n;
            fds[n++] = {ctrl, POLLIN, 0};
        }
        // While pbrt renders, look for its end every 10 ms (its final image is
        // read then; at 100 ms a restart waited up to 0.1 s for it).
        int r = poll(fds, n, !_finished.load() ? 10 : 100);
        if (r > 0 && (fds[0].revents & POLLIN)) {
            int c = accept4(_listenFd, nullptr, nullptr, SOCK_CLOEXEC);
            if (c >= 0) {
                if (conn >= 0)
                    close(conn);
                conn = c;
                buf.clear();
            }
        }
        if (r > 0 && connIndex >= 0 && (fds[connIndex].revents & (POLLIN | POLLHUP | POLLERR)))
            readDisplay(false);
        if (r > 0 && ctrlIndex >= 0 && (fds[ctrlIndex].revents & POLLIN)) {
            std::lock_guard<std::mutex> lock(_procMutex);
            char tmp[4096];
            ssize_t got = _active.fd == ctrl ? recv(ctrl, tmp, sizeof(tmp), MSG_DONTWAIT) : -1;
            if (got > 0) {
                _replyBuffer.append(tmp, got);
                size_t nl;
                while ((nl = _replyBuffer.find('\n')) != std::string::npos) {
                    std::string line = _replyBuffer.substr(0, nl);
                    _replyBuffer.erase(0, nl + 1);
                    // pbrt closed the display before "done": take its last pixels.
                    if (line.compare(0, 4, "done") == 0)
                        readDisplay(true);
                    _HandleReply(line);
                }
            }
        }
        if (const int end = _apiEnd.exchange(0)) {
            TimingNote(end == 1 ? "render done" : "render ended");
            // pbrt closed the display before the end came: its last pixels.
            readDisplay(true);
            const bool wasFinished = _finished.load();  // (stopped or killed: no failure)
            _HandleReply(end == 1 ? "done\tok" : end == 2 ? "done\tstopped" : "done\tfailed");
            if (end == 3 && !wasFinished)
                _ReportFailure(0);
        }
        if (_pid.load() > 0)
            _Reap(false);
    }
    if (conn >= 0)
        close(conn);
}

///////////////////////////////////////////////////////////////////////////
// SCENEAPI.md step 4b: the scene through the scene API.

#ifdef PUNKRAY_SCENE_API

bool PbrtSession::HaveSceneApi() { return true; }

void PbrtSession::_DropApi() { _api.reset(); }

void PbrtSession::_StopApi()
{
    if (_api && _api->scene) {
        std::lock_guard<std::mutex> lock(_api->renderMutex);
        _api->stopRequested = true;
        _api->scene->Stop();
    }
}

bool PbrtSession::StartApi(const std::string &pbrtExe, const std::string &sceneText,
                           const std::string &colorSpace, const std::string &outputPfm,
                           const std::string &logFile, int width, int height, int nThreads,
                           const std::vector<std::string> &extraArgs, bool warmSpare,
                           const std::vector<SessionChunk> *chunks)
{
    Stop();
    if (_listenFd < 0)
        return false;
    if (_InProcess())
        warmSpare = false;  // PERFPLAN P1.8: one pbrt, in this process
    _ResetImage(width, height, outputPfm);
    _outputPfm = outputPfm;
    unlink(outputPfm.c_str());

    const std::string display = "127.0.0.1:" + std::to_string(_port);
    std::vector<std::string> args = {pbrtExe, "--display-server", display, "--display-stats"};
    if (nThreads > 0) {
        args.push_back("--nthreads");
        args.push_back(std::to_string(nThreads));
    }
    for (const std::string &a : extraArgs)
        args.push_back(a);
    AddProductCacheArgs(&args);
    AddTiledTextureArgs(&args);
    std::string key = "api\n";
    for (const std::string &a : args)
        key += a + '\n';
    const std::string logDir = logFile.substr(0, logFile.find_last_of('/'));

    std::unique_lock<std::mutex> lock(_procMutex);
    if (!warmSpare || _spare.key != key)
        _Kill(&_spare);
    if (_active.pid > 0 && (!_active.api || _active.key != key || !_api))
        _Kill(&_active);
    auto fail = [&](const std::string &why) {
        fprintf(stderr, "hdPunkRay: scene API: %s\n", why.c_str());
        if (FILE *f = fopen(_logFile.c_str(), "ab")) {
            fprintf(f, "Error: scene API: %s\n", why.c_str());
            fclose(f);
        }
        _Kill(&_active);
        _pid = 0;
        _failed = true;
        _finished = true;
        return false;
    };

    // SCENEAPI step 13: the header (up to WorldBegin) and the chunks.
    std::string header;
    std::vector<punkray::ChunkScene::Chunk> chunkList;
    if (chunks) {
        const size_t wb = sceneText.find("\nWorldBegin\n");
        header = sceneText.substr(0, wb == std::string::npos ? sceneText.size() : wb + 1);
        chunkList.reserve(chunks->size());
        for (const SessionChunk &c : *chunks) {
            punkray::ChunkScene::Chunk k{c.key, c.text, {}};
            for (const SessionBuffer &b : c.buffers) {
                static const punkray::ElemType types[] = {
                    punkray::ElemType::Float, punkray::ElemType::Int, punkray::ElemType::Point2,
                    punkray::ElemType::Point3, punkray::ElemType::Normal3};
                k.buffers.push_back({b.name, types[b.type], b.count, b.data});
            }
            chunkList.push_back(std::move(k));
        }
    }
    auto sendChunks = [&](const char *what) {
        punkray::Status s;
        if (!_api->chunks)
            _api->chunks = std::make_unique<punkray::ChunkScene>(*_api->scene, colorSpace);
        if (!(s = _api->chunks->Update(header, chunkList)))
            return s;
        if (TimingOn()) {
            const punkray::ChunkScene::Stats &cs = _api->chunks->stats();
            TimingNote(std::string(what) + " (chunks: " + std::to_string(cs.same) + " same, " +
                       std::to_string(cs.edited) + " edited, " + std::to_string(cs.remade) +
                       " remade, " + std::to_string(cs.added) + " added, " +
                       std::to_string(cs.removed) + " removed; " + std::to_string(cs.calls) +
                       " calls" + (cs.view ? ", view" : "") + ")");
        }
        return s;
    };
    // A process that took text last goes on with chunks after a Reset (a
    // ChunkScene's first Update), and the other way round TextScene's Replace.
    const bool chunkedBefore = _api && _api->chunks;
    if (_api && !chunks)
        _api->chunks.reset();
    const bool keep = _active.pid > 0 && !chunks && !chunkedBefore &&
                      _api->text->CanUpdate(sceneText);
    // PERFPLAN P1.1: a changed world goes to the running process, which frees
    // the old one (CPU and GPU). Not after a failed render, and not with
    // PUNKRAY_WORLD_IN_PLACE=0 (a new process: the warm spare on the GPU).
    const char *inPlaceEnv = getenv("PUNKRAY_WORLD_IN_PLACE");
    const bool inPlace = !keep && _active.pid > 0 && !_failed.load() &&
                         !(inPlaceEnv && std::string(inPlaceEnv) == "0");
    punkray::Status st;
    if (keep) {
        // The world as last time: the view alone (pbrt rebinds the world).
        _logFile = _active.log;
        if (!(st = _api->text->Update(sceneText)))
            return fail(st.message);
        TimingNote("sent (view)");
    } else if (inPlace && chunks) {
        _logFile = _active.log;
        if (!(st = sendChunks("sent (world, in place)")))
            return fail(st.message);
    } else if (inPlace) {
        _logFile = _active.log;
        if (!(st = _api->text->Replace(sceneText)))
            return fail(st.message);
        TimingNote("sent (world, in place)");
    } else {
        if (_active.pid > 0)
            _Kill(&_active);
        Proc p;
        if (warmSpare && _spare.pid > 0) {
            int status = 0;
            if (waitpid(_spare.pid, &status, WNOHANG) == 0) {
                p = _spare;
                _spare = Proc();
            } else {
                _spare.pid = 0;  // it died (now reaped)
                _Kill(&_spare);
            }
        }
        if (p.pid <= 0)
            p = _SpawnServe(args, key, logFile, true);
        if (p.pid <= 0)
            return fail("cannot start " + pbrtExe);
        punkray::SceneOptions so;
        so.device = std::find(extraArgs.begin(), extraArgs.end(), "--gpu") != extraArgs.end()
                        ? "gpu"
                        : "cpu";
        so.threads = nThreads;
        so.colorSpace = colorSpace;
        punkray::RemoteOptions ro;
        ro.displayServer = display;
        auto api = std::make_unique<Api>();
        // pbrt's output goes to the log the process was started with.
        _logFile = p.log;
        api->sink = std::make_unique<EndSink>(&_apiEnd, p.log);
        const int fd = p.fd;
        p.fd = -1;  // the connection owns it from here
        _active = p;
        _pid = 0;
        api->scene = punkray::RemoteScene::Connect(fd, so, ro, &st);
        if (!api->scene)
            return fail(st.message);
        api->text = std::make_unique<punkray::TextScene>(*api->scene, colorSpace);
        _api = std::move(api);
        if (chunks) {
            if (!(st = sendChunks("sent (new process)")))
                return fail(st.message);
        } else {
            if (!(st = _api->text->Update(sceneText)))
                return fail(st.message);
            TimingNote("sent (new process)");
        }
        std::lock_guard<std::mutex> sl(_statsMutex);
        _memCurrent = _memPeak = 0;  // a new process
    }
    _apiEnd = 0;
    _failed = false;
    _finished = false;
    _ResetStats();
    _startTime = _Now();
    _pid = _active.pid;
    Api *a = _api.get();
    if (a->worker.joinable())
        a->worker.join();  // the last render's (Render returns at once)
    a->stopRequested = false;
    a->worker = std::thread([this, a]() {
        punkray::SceneInterface::CommitReport report;
        punkray::Status s = a->scene->Commit(&report);
        if (TimingOn()) {
            std::string rebuilt;
            for (const std::string &what : report.rebuilt)
                rebuilt += (rebuilt.empty() ? "" : "+") + what;
            TimingNote("committed (pbrt: " + (rebuilt.empty() ? "nothing" : rebuilt) + " " +
                       std::to_string(report.seconds).substr(0, 5) + " s)");
        }
        if (s) {
            std::lock_guard<std::mutex> lock(a->renderMutex);
            if (a->stopRequested) {
                _apiEnd = 2;  // stopped before it started
                return;
            }
            s = a->scene->Render(a->sink.get());
        }
        if (!s) {
            a->sink->Message(punkray::LogLevel::Error, "scene API: " + s.message);
            _apiEnd = 3;
        }
    });
    // L4 A: the next process starts initializing now.
    if (warmSpare && _spare.pid <= 0)
        _spare = _SpawnServe(args, key,
                             logDir + "/pbrt_spare_" + std::to_string(++_spareCount) + ".log",
                             true);
    return true;
}

#else  // no scene API in this build
bool PbrtSession::HaveSceneApi() { return false; }
void PbrtSession::_DropApi() { _api.reset(); }
void PbrtSession::_StopApi() {}
bool PbrtSession::StartApi(const std::string &, const std::string &, const std::string &,
                           const std::string &, const std::string &, int, int, int,
                           const std::vector<std::string> &, bool,
                           const std::vector<SessionChunk> *)
{
    return false;
}

#endif  // PUNKRAY_SCENE_API

} // namespace punkray
