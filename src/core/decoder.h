#pragma once
#include <QByteArray>
#include <QImage>

#include <memory>

namespace aspeed {
class Decoder;
}

namespace aten {
class Decoder
{
public:
    Decoder();
    ~Decoder();
    Decoder(const Decoder&) = delete;
    Decoder& operator=(const Decoder&) = delete;
    void resize(QSize size);

    void setFrame(const QImage& image)
    {
        frame = image;
    }

    bool decode(const QByteArray& packet, quint32 encoding);
    bool decodeAspeed(
        QByteArrayView data,
        bool chroma420,
        quint8 quality,
        quint8 advancedQuality);

    const QImage& image() const
    {
        return frame;
    }

private:
    QImage frame;
    QByteArray palette = QByteArray(1024, 0);
    bool decodePlanes(const QByteArray& packet);
    std::unique_ptr<aspeed::Decoder> aspeedDecoder;
};
}   // namespace aten
