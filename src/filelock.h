#pragma once

#include <QDeadlineTimer>
#include <QFile>
#include <QString>
#include <QThread>
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

// Keeps every other Modbox process and thread out while a file or folder is read and changed. The
// kernel lets go of it when a process dies, however it dies. It doesn't nest: taking the same lock
// twice waits for itself.
class FileLock {
public:
    FileLock(const QString &path, int openFlags, int waitMs)
        : m_fd(::open(QFile::encodeName(path).constData(), openFlags | O_CLOEXEC, 0644)) {
        const QDeadlineTimer deadline(waitMs);
        while (m_fd >= 0 && !m_held) {
            // Some network drives have no locks at all; mods still have to work there.
            m_held = ::flock(m_fd, LOCK_EX | LOCK_NB) == 0 || (errno != EWOULDBLOCK && errno != EINTR);
            if (m_held || deadline.hasExpired())
                break;
            QThread::msleep(20);
        }
    }
    ~FileLock() {
        if (m_fd >= 0)
            ::close(m_fd);
    }
    Q_DISABLE_COPY_MOVE(FileLock)

    bool opened() const { return m_fd >= 0; }
    bool held() const { return m_held; }

private:
    int m_fd = -1;
    bool m_held = false;
};
