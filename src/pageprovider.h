#pragma once

#include <QMutex>
#include <QByteArray>
#include <QQuickAsyncImageProvider>
#include <QThreadPool>

#include <memory>

struct RenderSource {
    ~RenderSource() { password.fill('\0'); }

    QMutex mutex;
    QString path;
    QByteArray password;
    int generation = 0;
};

class PageProvider : public QQuickAsyncImageProvider {
public:
    PageProvider();
    ~PageProvider() override;

    void setDocument(const QString &path, int generation, const QByteArray &password = {});
    QQuickImageResponse *requestImageResponse(const QString &id, const QSize &requestedSize) override;

private:
    std::shared_ptr<RenderSource> m_source;
    QThreadPool m_pool;
};
