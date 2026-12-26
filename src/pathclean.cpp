#include "pathclean.h"

#ifdef OMABLEND_OIDN
#include <OpenImageDenoise/oidn.h>
#endif

namespace PathTrace::parts {

#ifdef OMABLEND_OIDN

struct Cleaner::Inside {
    OIDNDevice device = nullptr;
    OIDNFilter filter = nullptr;
    // What the filter was made for. It reads and writes these where they
    // lie, so they are filled anew for each picture and never moved.
    std::vector<V3> light, albedo, normal, clean;
    QSize size;
    bool quick = false;
    const std::function<bool()> *stopped = nullptr;

    ~Inside() {
        if (filter)
            oidnReleaseFilter(filter);
        if (device)
            oidnReleaseDevice(device);
    }
    // Asked by the filter as it goes; false ends it.
    static bool goOn(void *inside, double) {
        const auto *stopped = static_cast<Inside *>(inside)->stopped;
        return !(stopped && *stopped && (*stopped)());
    }
    void make(const QSize &wanted, bool quickly) {
        if (filter)
            oidnReleaseFilter(filter);
        filter = oidnNewFilter(device, "RT");
        size = wanted, quick = quickly;
        const size_t w = size_t(size.width()), h = size_t(size.height());
        const auto image = [&](const char *name, std::vector<V3> &pixels) {
            pixels.resize(w * h);
            oidnSetSharedFilterImage(filter, name, pixels.data(), OIDN_FORMAT_FLOAT3, w, h, 0, 0, 0);
        };
        image("color", light);
        image("albedo", albedo);
        image("normal", normal);
        image("output", clean);
        oidnSetFilterBool(filter, "hdr", true);
        if (quick)
            oidnSetFilterInt(filter, "quality", OIDN_QUALITY_FAST);
        oidnSetFilterProgressMonitorFunction(filter, goOn, this);
        oidnCommitFilter(filter);
    }
};

Cleaner::Cleaner(int threads) : m(std::make_unique<Inside>()) {
    static_assert(sizeof(V3) == 3 * sizeof(float));
    m->device = oidnNewDevice(OIDN_DEVICE_TYPE_CPU);
    if (!m->device)
        return;
    if (threads > 0) {
        oidnSetDeviceInt(m->device, "numThreads", threads);
        // Tied to a processor each, they would be in the way of the window's.
        oidnSetDeviceBool(m->device, "setAffinity", false);
    }
    oidnCommitDevice(m->device);
}

bool Cleaner::available() { return true; }

bool Cleaner::clean(std::vector<V3> &light, const std::vector<V3> &albedo, const std::vector<V3> &normal, const QSize &size, bool quick,
                    const std::function<bool()> &stopped) {
    if (!m->device || (stopped && stopped()))
        return false;
    if (!m->filter || m->size != size || m->quick != quick)
        m->make(size, quick);
    m->light = light, m->albedo = albedo, m->normal = normal;
    m->stopped = &stopped;
    oidnExecuteFilter(m->filter);
    m->stopped = nullptr;
    const char *message = nullptr;
    if (oidnGetDeviceError(m->device, &message) != OIDN_ERROR_NONE)
        return false;
    light = m->clean;
    return true;
}

bool Cleaner::cleanWithin(int megabytes, std::vector<V3> &light, const std::vector<V3> &albedo, const std::vector<V3> &normal, const QSize &size) {
    const OIDNDevice device = oidnNewDevice(OIDN_DEVICE_TYPE_CPU);
    if (!device)
        return false;
    oidnCommitDevice(device);
    const OIDNFilter filter = oidnNewFilter(device, "RT");
    const size_t w = size_t(size.width()), h = size_t(size.height());
    // It only reads what isn't its output, though it asks for all alike.
    const auto image = [&](const char *name, const std::vector<V3> &pixels) {
        oidnSetSharedFilterImage(filter, name, const_cast<V3 *>(pixels.data()), OIDN_FORMAT_FLOAT3, w, h, 0, 0, 0);
    };
    image("color", light);
    image("albedo", albedo);
    image("normal", normal);
    image("output", light);
    oidnSetFilterBool(filter, "hdr", true);
    oidnSetFilterInt(filter, "maxMemoryMB", megabytes);
    oidnCommitFilter(filter);
    oidnExecuteFilter(filter);
    const char *message = nullptr;
    const bool good = oidnGetDeviceError(device, &message) == OIDN_ERROR_NONE;
    oidnReleaseFilter(filter);
    oidnReleaseDevice(device);
    return good;
}

void Cleaner::rest() {
    if (m->filter)
        oidnReleaseFilter(m->filter);
    m->filter = nullptr;
    for (std::vector<V3> *pixels : {&m->light, &m->albedo, &m->normal, &m->clean})
        std::vector<V3>().swap(*pixels);
}

#else

struct Cleaner::Inside {};
void Cleaner::rest() {}
Cleaner::Cleaner(int) {}
bool Cleaner::available() { return false; }
bool Cleaner::clean(std::vector<V3> &, const std::vector<V3> &, const std::vector<V3> &, const QSize &, bool, const std::function<bool()> &) {
    return false;
}
bool Cleaner::cleanWithin(int, std::vector<V3> &, const std::vector<V3> &, const std::vector<V3> &, const QSize &) { return false; }

#endif

Cleaner::~Cleaner() = default;

} // namespace PathTrace::parts
