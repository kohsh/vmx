/**
 * @file VolumeMemory.cpp
 * @brief Background saving for VolumeMemory.
 * @ingroup internal_core
 */

/* ==== Library Includes =================================================== */
#include "VolumeMemory.h"

/* ==== Application Includes =============================================== */
#include <vmx/Log.h>

/* ==== Standard Library Includes ========================================== */
#include <utility>

namespace vmx
{

VolumeMemory::VolumeMemory
(
    std::filesystem::path file,
    std::chrono::milliseconds saveDelay
)
  : m_store(std::move(file)),
    m_saveDelay(saveDelay),
    m_lastError(m_store.loadError())
{
    if (!m_lastError.empty())
    {
        logMessage(LogLevel::Warning, "VolumeMemory", m_lastError);
    }
    m_thread = std::thread([this]() { run(); });
}

VolumeMemory::~VolumeMemory()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_bStopping = true;
    }
    m_cv.notify_all();
    m_thread.join();
    flush();
}

std::optional<float>
VolumeMemory::recall
(
    const std::string &key
) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_store.find(key);
}

void
VolumeMemory::remember
(
    const std::string &key,
    float volume
)
{
    bool bChanged = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        bChanged = m_store.remember(key, volume);
        m_bDirty = m_bDirty || bChanged;
    }
    if (bChanged)
    {
        m_cv.notify_all();
    }
}

void
VolumeMemory::flush()
{
    std::unique_lock<std::mutex> lock(m_mutex);
    saveLocked(lock);
}

std::string
VolumeMemory::lastError() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_lastError;
}

void
VolumeMemory::run()
{
    std::unique_lock<std::mutex> lock(m_mutex);
    while (!m_bStopping)
    {
        m_cv.wait(lock, [this]() { return m_bDirty || m_bStopping; });
        if (m_bStopping)
        {
            break;
        }
        // Gather the changes that follow for a moment into one write.
        m_cv.wait_for(lock, m_saveDelay, [this]() { return m_bStopping; });
        saveLocked(lock);
    }
}

/** Writes outside the lock, from a copy, so callers never wait on the disk;
 *  one save at a time, so two never share the temporary file. */
void
VolumeMemory::saveLocked
(
    std::unique_lock<std::mutex> &lock
)
{
    m_cv.wait(lock, [this]() { return !m_bSaving; });
    if (!m_bDirty)
    {
        return;
    }
    m_bDirty = false;
    m_bSaving = true;
    const AppVolumeStore snapshot = m_store;
    lock.unlock();
    std::string error;
    const bool bSaved = snapshot.save(error);
    lock.lock();
    m_bSaving = false;
    m_cv.notify_all();
    if (bSaved)
    {
        m_lastError.clear();
        return;
    }
    m_lastError = error;
    lock.unlock();
    logMessage(LogLevel::Warning, "VolumeMemory", error);
    lock.lock();
}

} // namespace vmx
