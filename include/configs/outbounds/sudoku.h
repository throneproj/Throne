#pragma once

#include "include/configs/common/Outbound.h"
#include "include/configs/common/TLS.h"

namespace Configs
{
    inline constexpr auto kSudokuUdpOn = "on";
    inline constexpr auto kSudokuUdpOff = "off";
    inline constexpr auto kSudokuUdpForce = "force";

    inline QStringList sudokuUdpModes = {kSudokuUdpOn, kSudokuUdpOff, kSudokuUdpForce};
    inline QStringList sudokuTableTypes = {"prefer_ascii", "prefer_entropy"};

    // The core allocates the pool up front.
    inline constexpr int kSudokuMaxConnections = 256;

    namespace Checks {
        QString SudokuPaddingRate(const QString &rate);
        QString SudokuForceTls(const QString &udpMode, bool httpMask, bool tls);
    }

    // Version 2 of the protocol, tsudoku's; version 1 is a different one under the same name.
    class sudoku : public outbound
    {
        public:
        QString private_key;
        QString server_public_key;
        QString udp_mode = kSudokuUdpOn;
        int connections = 2;
        double padding_rate = 0;
        QString table_type = "prefer_ascii";
        bool http_mask = false;
        QString http_mask_host;
        std::shared_ptr<TLS> tls = std::make_shared<TLS>();

        bool HasTLS() override {
            return true;
        }

        std::shared_ptr<TLS> GetTLS() override {
            return tls;
        }

        bool DropsReality() override {
            return udp_mode == kSudokuUdpForce;
        }

        bool TlsOverTcp() const { return http_mask && udp_mode != kSudokuUdpForce; }

        // The Host the core sends when http_mask_host is empty.
        QString DefaultHttpMaskHost() const;

        bool ParseFromLink(const QString& link) override;
        bool ParseFromJson(const QJsonObject& object) override;
        bool ParseFromClash(const clash::Proxies& object) override;
        QString ExportToLink() override;
        QJsonObject ExportToJson() override;
        QJsonObject ExportIdentity() override;
        BuildResult Build() override;

        QString DisplayType() override;
        SecurityInfo GetSecurity() override;

        void Validate(Validation::Issues &issues) override;

        private:
        bool parseLinkHttpht(const QJsonValue& value);
        QJsonObject fields() const;
    };
}
