#include <set>
#include "esphome/core/log.h"
#include "esphome/core/util.h"
#include "esphome/core/hal.h"
#include "util.h"
#include "protocol_nasa.h"
#include "debug_mqtt.h"

esphome::samsung_ac::Packet packet_;

namespace esphome
{
    namespace samsung_ac
    {
        struct PacketInfo
        {
            Packet packet;
            int retry_count;
            uint32_t last_sent_time;
        };

        int variable_to_signed(int value)
        {
            if (value < 65535 /*uint16 max*/)
                return value;
            return value - (int)65535 /*uint16 max*/ - 1.0;
        }

#define LOG_MESSAGE(message_name, temp, source, dest)                                                             \
    if (debug_log_messages)                                                                                       \
    {                                                                                                             \
        ESP_LOGW(TAG, "s:%s d:%s " #message_name " %g", source.c_str(), dest.c_str(), static_cast<double>(temp)); \
    }

        uint16_t crc16(std::vector<uint8_t> &data, int startIndex, int length)
        {
            uint16_t crc = 0;
            for (int index = startIndex; index < startIndex + length; ++index)
            {
                crc = crc ^ ((uint16_t)((uint8_t)data[index]) << 8);
                for (uint8_t i = 0; i < 8; i++)
                {
                    if (crc & 0x8000)
                        crc = (crc << 1) ^ 0x1021;
                    else
                        crc <<= 1;
                }
            }
            return crc;
        };

        Address Address::get_my_address()
        {
            Address address;
            address.klass = AddressClass::JIGTester;
            address.channel = 0xFF;
            address.address = 0;
            return address;
        }

        Address Address::parse(const std::string &str)
        {
            Address address;
            char *pEnd;
            address.klass = (AddressClass)strtol(str.c_str(), &pEnd, 16);
            pEnd++; // .
            address.channel = strtol(pEnd, &pEnd, 16);
            pEnd++; // .
            address.address = strtol(pEnd, &pEnd, 16);
            return address;
        }

        void Address::decode(std::vector<uint8_t> &data, unsigned int index)
        {
            klass = (AddressClass)data[index];
            channel = data[index + 1];
            address = data[index + 2];
        }

        void Address::encode(std::vector<uint8_t> &data)
        {
            data.push_back((uint8_t)klass);
            data.push_back(channel);
            data.push_back(address);
        }

        std::string Address::to_string()
        {
            char str[9];
            sprintf(str, "%02x.%02x.%02x", (uint8_t)klass, (uint8_t)channel, (uint8_t)address);
            return std::string(str);
        }

        void Command::decode(std::vector<uint8_t> &data, unsigned int index)
        {
            packetInformation = ((int)data[index] & 128) >> 7 == 1;
            protocolVersion = (uint8_t)(((int)data[index] & 96) >> 5);
            retryCount = (uint8_t)(((int)data[index] & 24) >> 3);
            packetType = (PacketType)(((int)data[index + 1] & 240) >> 4);
            dataType = (DataType)((int)data[index + 1] & 15);
            packetNumber = data[index + 2];
        }

        void Command::encode(std::vector<uint8_t> &data)
        {
            data.push_back((uint8_t)((((int)packetInformation ? 1 : 0) << 7) + ((int)protocolVersion << 5) + ((int)retryCount << 3)));
            data.push_back((uint8_t)(((int)packetType << 4) + (int)dataType));
            data.push_back(packetNumber);
        }

        std::string Command::to_string()
        {
            std::string str;
            str += "{";
            str += "PacketInformation: " + std::to_string(packetInformation) + ";";
            str += "ProtocolVersion: " + std::to_string(protocolVersion) + ";";
            str += "RetryCount: " + std::to_string(retryCount) + ";";
            str += "PacketType: " + std::to_string((int)packetType) + ";";
            str += "DataType: " + std::to_string((int)dataType) + ";";
            str += "PacketNumber: " + std::to_string(packetNumber);
            str += "}";
            return str;
        }

        MessageSet MessageSet::decode(std::vector<uint8_t> &data, unsigned int index, int capacity)
        {
            MessageSet set = MessageSet((MessageNumber)((uint32_t)data[index] * 256U + (uint32_t)data[index + 1]));
            switch (set.type)
            {
            case Enum:
                set.value = (int)data[index + 2];
                set.size = 3;
                break;
            case Variable:
                set.value = (int)data[index + 2] << 8 | (int)data[index + 3];
                set.size = 4;
                break;
            case LongVariable:
                set.value = (int)data[index + 2] << 24 | (int)data[index + 3] << 16 | (int)data[index + 4] << 8 | (int)data[index + 5];
                set.size = 6;
                break;

            case Structure:
                if (capacity != 1)
                {
                    ESP_LOGE(TAG, "structure messages can only have one message but is %d", capacity);
                    return set;
                }
                Buffer buffer;
                set.size = data.size() - index - 3; // 3=end bytes
                buffer.size = set.size - 2;
                for (int i = 0; i < buffer.size; i++)
                {
                    buffer.data[i] = data[i];
                }
                set.structure = buffer;
                break;
            default:
                ESP_LOGE(TAG, "Unkown type");
            }

            return set;
        };

        void MessageSet::encode(std::vector<uint8_t> &data)
        {
            uint16_t messageNumber = (uint16_t)this->messageNumber;
            data.push_back((uint8_t)((messageNumber >> 8) & 0xff));
            data.push_back((uint8_t)(messageNumber & 0xff));

            switch (type)
            {
            case Enum:
                data.push_back((uint8_t)value);
                break;
            case Variable:
                data.push_back((uint8_t)(value >> 8) & 0xff);
                data.push_back((uint8_t)(value & 0xff));
                break;
            case LongVariable:
                data.push_back((uint8_t)(value & 0x000000ff));
                data.push_back((uint8_t)((value & 0x0000ff00) >> 8));
                data.push_back((uint8_t)((value & 0x00ff0000) >> 16));
                data.push_back((uint8_t)((value & 0xff000000) >> 24));
                break;

            case Structure:
                for (int i = 0; i < structure.size; i++)
                {
                    data.push_back(structure.data[i]);
                }
                break;
            default:
                ESP_LOGE(TAG, "Unkown type");
            }
        }

        std::string MessageSet::to_string()
        {
            switch (type)
            {
            case Enum:
                return "Enum " + long_to_hex((uint16_t)messageNumber) + " = " + std::to_string(value);
            case Variable:
                return "Variable " + long_to_hex((uint16_t)messageNumber) + " = " + std::to_string(value);
            case LongVariable:
                return "LongVariable " + long_to_hex((uint16_t)messageNumber) + " = " + std::to_string(value);
            case Structure:
                return "Structure #" + long_to_hex((uint16_t)messageNumber) + " = " + std::to_string(structure.size);
            default:
                return "Unknown";
            }
        }

        static int _packetCounter = 0;

        /* std::vector<Packet> out; */
        std::vector<PacketInfo> sent_packets;

        /*
                class OutgoingPacket
                {
                public:
                    OutgoingPacket(uint32_t timeout_seconds, Packet packet)
                    {
                        this->timeout_mili = millis() + (timeout_seconds * 1000);
                        Packet = packet;
                    }

                    // std::function<void(float)> Func;
                    Packet Packet;

                    bool IsTimedout()
                    {
                        return timeout_mili < millis();
                    };

                private:
                    uint32_t timeout_mili{0}; // millis();
                };
        */
        Packet Packet::create(Address da, DataType dataType, MessageNumber messageNumber, int value)
        {
            Packet packet = createa_partial(da, dataType);
            MessageSet message(messageNumber);
            message.value = value;
            packet.messages.push_back(message);
            /* out.push_back(packet); */

            return packet;
        }

        Packet Packet::createa_partial(Address da, DataType dataType)
        {
            Packet packet;
            packet.sa = Address::get_my_address();
            packet.da = da;
            packet.command.packetInformation = true;
            packet.command.packetType = PacketType::Normal;
            packet.command.dataType = dataType;
            packet.command.packetNumber = _packetCounter++;
            return packet;
        }

        DecodeResult Packet::decode(std::vector<uint8_t> &data)
        {
            if (data[0] != 0x32)
                return DecodeResult::InvalidStartByte;

            if (data.size() < 16 || data.size() > 1500)
                return DecodeResult::UnexpectedSize;

            int size = (int)data[1] << 8 | (int)data[2];
            if (size + 2 != data.size())
                return DecodeResult::SizeDidNotMatch;

            if (data[data.size() - 1] != 0x34)
                return DecodeResult::InvalidEndByte;

            uint16_t crc_actual = crc16(data, 3, size - 4);
            uint16_t crc_expected = (int)data[data.size() - 3] << 8 | (int)data[data.size() - 2];
            if (crc_expected != crc_actual)
            {
                ESP_LOGW(TAG, "NASA: invalid crc - got %d but should be %d: %s", crc_actual, crc_expected, bytes_to_hex(data).c_str());
                return DecodeResult::CrcError;
            }

            unsigned int cursor = 3;

            sa.decode(data, cursor);
            cursor += sa.size;

            da.decode(data, cursor);
            cursor += da.size;

            command.decode(data, cursor);
            cursor += command.size;

            int capacity = (int)data[cursor];
            cursor++;

            messages.clear();
            for (int i = 1; i <= capacity; ++i)
            {
                MessageSet set = MessageSet::decode(data, cursor, capacity);
                messages.push_back(set);
                cursor += set.size;
            }

            return DecodeResult::Ok;
        };

        std::vector<uint8_t> Packet::encode()
        {
            std::vector<uint8_t> data;

            data.push_back(0x32);
            data.push_back(0); // size
            data.push_back(0); // size
            sa.encode(data);
            da.encode(data);
            command.encode(data);

            data.push_back((uint8_t)messages.size());
            for (int i = 0; i < messages.size(); i++)
            {
                messages[i].encode(data);
            }

            int endPosition = data.size() + 1;
            data[1] = (uint8_t)(endPosition >> 8);
            data[2] = (uint8_t)(endPosition & (int)0xFF);

            uint16_t checksum = crc16(data, 3, endPosition - 4);
            data.push_back((uint8_t)((unsigned int)checksum >> 8));
            data.push_back((uint8_t)((unsigned int)checksum & (unsigned int)0xFF));

            data.push_back(0x34);

            /*
            for (int i = 0; i < 100; ++i)
                data.insert(data.begin(), 0x55); // Preamble
            */

            return data;
        };

        std::string Packet::to_string()
        {
            std::string str;
            str += "#Packet Src:" + sa.to_string() + " Dst:" + da.to_string() + " " + command.to_string() + "\n";

            for (int i = 0; i < messages.size(); i++)
            {
                if (i > 0)
                    str += "\n";
                str += " > " + messages[i].to_string();
            }

            return str;
        }

        int fanmode_to_nasa_fanmode(FanMode mode)
        {
            // This stuff did not exists in XML only in Remcode.dll
            switch (mode)
            {
            case FanMode::Low:
                return 1;
            case FanMode::Mid:
                return 2;
            case FanMode::High:
                return 3;
            case FanMode::Turbo:
                return 4;
            case FanMode::Auto:
            default:
                return 0;
            }
        }

        void NasaProtocol::publish_request(MessageTarget *target, const std::string &address, ProtocolRequest &request)
        {
            Packet packet;

            if (request.mode)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                request.power = true; // ensure system turns on when mode is set
                MessageSet mode(MessageNumber::ENUM_in_operation_mode);
                mode.value = (int)request.mode.value();
                packet.messages.push_back(mode);
            }

            if (request.waterheatermode)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                request.water_heater_power = true; // ensure system turns on when mode is set
                MessageSet waterheatermode(MessageNumber::ENUM_in_water_heater_mode);
                waterheatermode.value = (int)request.waterheatermode.value();
                packet.messages.push_back(waterheatermode);
            }

            if (request.power)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet power(MessageNumber::ENUM_in_operation_power);
                power.value = request.power.value() ? 1 : 0;
                packet.messages.push_back(power);
            }
            if (request.power_zone2)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet power_zone2(MessageNumber::ENUM_in_operation_power_zone2);
                power_zone2.value = request.power_zone2.value() ? 1 : 0;
                packet.messages.push_back(power_zone2);
            }


            if (request.main_switch)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet main_switch(MessageNumber::ENUM_in_main_switch);
                main_switch.value = request.main_switch.value() ? 1 : 0;
                packet.messages.push_back(main_switch);
            }

            if (request.quiet_mode)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet quiet_mode(MessageNumber::ENUM_in_quiet_mode);
                quiet_mode.value = request.quiet_mode.value() ? 1 : 0;
                packet.messages.push_back(quiet_mode);
            }

            if (request.rfsv1011)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Read);
                MessageSet fsv_read0(MessageNumber::VAR_in_fsv1011);
                fsv_read0.value = 0;
                packet.messages.push_back(fsv_read0);
            }

            if (request.rfsv1012)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Read);
                MessageSet fsv_read0(MessageNumber::VAR_in_fsv1012);
                fsv_read0.value = 0;
                packet.messages.push_back(fsv_read0);
            }

            if (request.rfsv1021)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Read);
                MessageSet fsv_read0(MessageNumber::VAR_in_fsv1021);
                fsv_read0.value = 0;
                packet.messages.push_back(fsv_read0);
            }
            if (request.rfsv1022)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Read);
                MessageSet fsv_read0(MessageNumber::VAR_in_fsv1022);
                fsv_read0.value = 0;
                packet.messages.push_back(fsv_read0);
            }
            if (request.rfsv1031)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Read);
                MessageSet fsv_read0(MessageNumber::VAR_in_fsv1031);
                fsv_read0.value = 0;
                packet.messages.push_back(fsv_read0);
            }
            if (request.rfsv1032)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Read);
                MessageSet fsv_read0(MessageNumber::VAR_in_fsv1032);
                fsv_read0.value = 0;
                packet.messages.push_back(fsv_read0);
            }
            if (request.rfsv1041)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Read);
                MessageSet fsv_read0(MessageNumber::VAR_in_fsv1041);
                fsv_read0.value = 0;
                packet.messages.push_back(fsv_read0);
            }
            if (request.rfsv1042)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Read);
                MessageSet fsv_read0(MessageNumber::VAR_in_fsv1042);
                fsv_read0.value = 0;
                packet.messages.push_back(fsv_read0);
            }
            if (request.rfsv1051)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Read);
                MessageSet fsv_read0(MessageNumber::VAR_in_fsv1051);
                fsv_read0.value = 0;
                packet.messages.push_back(fsv_read0);
            }
            if (request.rfsv1052)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Read);
                MessageSet fsv_read0(MessageNumber::VAR_in_fsv1052);
                fsv_read0.value = 0;
                packet.messages.push_back(fsv_read0);
            }
            if (request.rfsv5011)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Read);
                MessageSet fsv_read0(MessageNumber::VAR_in_fsv5011);
                fsv_read0.value = 0;
                packet.messages.push_back(fsv_read0);
            }
            if (request.rfsv5012)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Read);
                MessageSet fsv_read0(MessageNumber::VAR_in_fsv5012);
                fsv_read0.value = 0;
                packet.messages.push_back(fsv_read0);
            }
            if (request.rfsv5013)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Read);
                MessageSet fsv_read0(MessageNumber::VAR_in_fsv5013);
                fsv_read0.value = 0;
                packet.messages.push_back(fsv_read0);
            }
            if (request.rfsv5014)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Read);
                MessageSet fsv_read0(MessageNumber::VAR_in_fsv5014);
                fsv_read0.value = 0;
                packet.messages.push_back(fsv_read0);
            }
            if (request.rfsv5015)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Read);
                MessageSet fsv_read0(MessageNumber::VAR_in_fsv5015);
                fsv_read0.value = 0;
                packet.messages.push_back(fsv_read0);
            }
            if (request.rfsv5016)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Read);
                MessageSet fsv_read0(MessageNumber::VAR_in_fsv5016);
                fsv_read0.value = 0;
                packet.messages.push_back(fsv_read0);
            }
            
            if (request.fsv_read1)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Read);
                MessageSet fsv_read0(MessageNumber::VAR_in_fsv2011);
                fsv_read0.value = 0;
                packet.messages.push_back(fsv_read0);
                
                MessageSet fsv_read1(MessageNumber::VAR_in_fsv2012);
                fsv_read1.value = 0;
                packet.messages.push_back(fsv_read1);

                MessageSet fsv_read2(MessageNumber::VAR_in_fsv2021);
                fsv_read2.value = 0;
                packet.messages.push_back(fsv_read2);

                MessageSet fsv_read3(MessageNumber::VAR_in_fsv2022);
                fsv_read3.value = 0;
                packet.messages.push_back(fsv_read3);

                MessageSet fsv_read4(MessageNumber::VAR_in_fsv2031);
                fsv_read4.value = 0;
                packet.messages.push_back(fsv_read4);

                MessageSet fsv_read5(MessageNumber::VAR_in_fsv2032);
                fsv_read5.value = 0;
                packet.messages.push_back(fsv_read5);

                MessageSet fsv_read6(MessageNumber::VAR_in_fsv2051);
                fsv_read6.value = 0;
                packet.messages.push_back(fsv_read6);

                MessageSet fsv_read7(MessageNumber::VAR_in_fsv2052);
                fsv_read7.value = 0;
                packet.messages.push_back(fsv_read7);
            }

            if (request.fsv_read2)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Read);
                MessageSet fsv_read0(MessageNumber::VAR_in_fsv3021);
                fsv_read0.value = 0;
                packet.messages.push_back(fsv_read0);
                
                MessageSet fsv_read1(MessageNumber::VAR_in_fsv3022);
                fsv_read1.value = 0;
                packet.messages.push_back(fsv_read1);

                MessageSet fsv_read2(MessageNumber::VAR_in_fsv3023);
                fsv_read2.value = 0;
                packet.messages.push_back(fsv_read2);

                MessageSet fsv_read3(MessageNumber::VAR_in_fsv3024);
                fsv_read3.value = 0;
                packet.messages.push_back(fsv_read3);

                MessageSet fsv_read4(MessageNumber::VAR_in_fsv3025);
                fsv_read4.value = 0;
                packet.messages.push_back(fsv_read4);

                MessageSet fsv_read5(MessageNumber::VAR_in_fsv3026);
                fsv_read5.value = 0;
                packet.messages.push_back(fsv_read5);

                MessageSet fsv_read6(MessageNumber::ENUM_in_fsv3031);
                fsv_read6.value = 0;
                packet.messages.push_back(fsv_read6);

                MessageSet fsv_read7(MessageNumber::VAR_in_fsv3032);
                fsv_read7.value = 0;
                packet.messages.push_back(fsv_read7);             
            }

            if (request.fsv_read3)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Read);
                MessageSet fsv_read0(MessageNumber::VAR_in_fsv3033);
                fsv_read0.value = 0;
                packet.messages.push_back(fsv_read0);

                MessageSet fsv_read1(MessageNumber::ENUM_in_fsv3051);
                fsv_read1.value = 0;
                packet.messages.push_back(fsv_read1);

                MessageSet fsv_read2(MessageNumber::VAR_in_fsv3052);
                fsv_read2.value = 0;
                packet.messages.push_back(fsv_read2);
                
                MessageSet fsv_read3(MessageNumber::VAR_in_fsv3071);
                fsv_read3.value = 0;
                packet.messages.push_back(fsv_read3);
                
                MessageSet fsv_read4(MessageNumber::VAR_in_fsv3081);
                fsv_read4.value = 0;
                packet.messages.push_back(fsv_read4);

                MessageSet fsv_read5(MessageNumber::VAR_in_fsv3082);
                fsv_read5.value = 0;
                packet.messages.push_back(fsv_read5);

                MessageSet fsv_read6(MessageNumber::VAR_in_fsv3083);
                fsv_read6.value = 0;
                packet.messages.push_back(fsv_read6);                
            }

            if (request.fsv_read4)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Read);
                MessageSet fsv_read0(MessageNumber::VAR_in_fsv4011);
                fsv_read0.value = 0;
                packet.messages.push_back(fsv_read0);
                
                MessageSet fsv_read1(MessageNumber::VAR_in_fsv4012);
                fsv_read1.value = 0;
                packet.messages.push_back(fsv_read1);

                MessageSet fsv_read2(MessageNumber::VAR_in_fsv4013);
                fsv_read2.value = 0;
                packet.messages.push_back(fsv_read2);

                MessageSet fsv_read3(MessageNumber::VAR_in_fsv4021);
                fsv_read3.value = 0;
                packet.messages.push_back(fsv_read3);

                MessageSet fsv_read4(MessageNumber::VAR_in_fsv4022);
                fsv_read4.value = 0;
                packet.messages.push_back(fsv_read4);

                MessageSet fsv_read5(MessageNumber::ENUM_in_fsv4023);
                fsv_read5.value = 0;
                packet.messages.push_back(fsv_read5);

                MessageSet fsv_read6(MessageNumber::VAR_in_fsv4024);
                fsv_read6.value = 0;
                packet.messages.push_back(fsv_read6);

                MessageSet fsv_read7(MessageNumber::VAR_in_fsv4025);
                fsv_read7.value = 0;
                packet.messages.push_back(fsv_read7);

                MessageSet fsv_read8(MessageNumber::VAR_in_fsv1061);
                fsv_read8.value = 0;
                packet.messages.push_back(fsv_read8);
            }

            if (request.fsv_read5)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Read);
                MessageSet fsv_read0(MessageNumber::VAR_in_fsv4033);
                fsv_read0.value = 0;
                packet.messages.push_back(fsv_read0);

                MessageSet fsv_read1(MessageNumber::VAR_in_fsv4041);
                fsv_read1.value = 0;
                packet.messages.push_back(fsv_read1);

                MessageSet fsv_read2(MessageNumber::VAR_in_fsv4042);
                fsv_read2.value = 0;
                packet.messages.push_back(fsv_read2);
                
                MessageSet fsv_read3(MessageNumber::VAR_in_fsv4043);
                fsv_read3.value = 0;
                packet.messages.push_back(fsv_read3);
                
                MessageSet fsv_read4(MessageNumber::VAR_in_fsv4044);
                fsv_read4.value = 0;
                packet.messages.push_back(fsv_read4);

                MessageSet fsv_read5(MessageNumber::VAR_in_fsv4045);
                fsv_read5.value = 0;
                packet.messages.push_back(fsv_read5);

                MessageSet fsv_read6(MessageNumber::VAR_in_fsv4046);
                fsv_read6.value = 0;
                packet.messages.push_back(fsv_read6);

                MessageSet fsv_read7(MessageNumber::VAR_in_fsv4051);
                fsv_read7.value = 0;
                packet.messages.push_back(fsv_read7);

                MessageSet fsv_read8(MessageNumber::VAR_in_fsv1062);
                fsv_read8.value = 0;
                packet.messages.push_back(fsv_read8);
            }

            
            if (request.fsv_read6)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Read);
                MessageSet fsv_read1(MessageNumber::VAR_in_fsv2061);
                fsv_read1.value = 0;
                packet.messages.push_back(fsv_read1);

                MessageSet fsv_read2(MessageNumber::VAR_in_fsv2062);
                fsv_read2.value = 0;
                packet.messages.push_back(fsv_read2);

                MessageSet fsv_read3(MessageNumber::VAR_in_fsv2071);
                fsv_read3.value = 0;
                packet.messages.push_back(fsv_read3);

                MessageSet fsv_read4(MessageNumber::VAR_in_fsv2072);
                fsv_read4.value = 0;
                packet.messages.push_back(fsv_read4);

                MessageSet fsv_read5(MessageNumber::VAR_in_fsv4031);
                fsv_read5.value = 0;
                packet.messages.push_back(fsv_read5);

                MessageSet fsv_read6(MessageNumber::VAR_in_fsv4032);
                fsv_read6.value = 0;
                packet.messages.push_back(fsv_read6);

                MessageSet fsv_read7(MessageNumber::VAR_in_fsv4052);
                fsv_read7.value = 0;
                packet.messages.push_back(fsv_read7);

                MessageSet fsv_read8(MessageNumber::VAR_in_fsv4053);
                fsv_read8.value = 0;
                packet.messages.push_back(fsv_read8);
            }

            if (request.fsv_read7)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Read);
                MessageSet fsv_read1(MessageNumber::VAR_in_fsv5021);
                fsv_read1.value = 0;
                packet.messages.push_back(fsv_read1);

                MessageSet fsv_read2(MessageNumber::VAR_in_fsv5023);
                fsv_read2.value = 0;
                packet.messages.push_back(fsv_read2);

                MessageSet fsv_read3(MessageNumber::ENUM_in_fsv5041);
                fsv_read3.value = 0;
                packet.messages.push_back(fsv_read3);

                MessageSet fsv_read4(MessageNumber::VAR_in_fsv5042);
                fsv_read4.value = 0;
                packet.messages.push_back(fsv_read4);

                MessageSet fsv_read5(MessageNumber::ENUM_in_fsv5043);
                fsv_read5.value = 0;
                packet.messages.push_back(fsv_read5);

                MessageSet fsv_read6(MessageNumber::ENUM_in_fsv5051);
                fsv_read6.value = 0;
                packet.messages.push_back(fsv_read6);

                MessageSet fsv_read7(MessageNumber::ENUM_in_fsv5081);
                fsv_read7.value = 0;
                packet.messages.push_back(fsv_read7);

                MessageSet fsv_read8(MessageNumber::VAR_in_fsv5082);
                fsv_read8.value = 0;
                packet.messages.push_back(fsv_read8);
            }

            if (request.fsv_read8)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Read);
                MessageSet fsv_read1(MessageNumber::VAR_in_fsv5083);
                fsv_read1.value = 0;
                packet.messages.push_back(fsv_read1);

                MessageSet fsv_read2(MessageNumber::ENUM_in_fsv5091);
                fsv_read2.value = 0;
                packet.messages.push_back(fsv_read2);

                MessageSet fsv_read3(MessageNumber::VAR_in_fsv5092);
                fsv_read3.value = 0;
                packet.messages.push_back(fsv_read3);

                MessageSet fsv_read4(MessageNumber::VAR_in_fsv5093);
                fsv_read4.value = 0;
                packet.messages.push_back(fsv_read4);

                MessageSet fsv_read5(MessageNumber::ENUM_in_fsv5094);
                fsv_read5.value = 0;
                packet.messages.push_back(fsv_read5);

                MessageSet fsv_read6(MessageNumber::ENUM_in_fsv5051);
                fsv_read6.value = 0;
                packet.messages.push_back(fsv_read6);

                MessageSet fsv_read7(MessageNumber::ENUM_in_fsv5081);
                fsv_read7.value = 0;
                packet.messages.push_back(fsv_read7);

                MessageSet fsv_read8(MessageNumber::VAR_in_fsv5082);
                fsv_read8.value = 0;
                packet.messages.push_back(fsv_read8);
            }

            if (request.energy_read)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Read);
                MessageSet energy_read1(MessageNumber::LVAR_OUT_CONTROL_WATTMETER_ALL_UNIT_ACCUM);
                energy_read1.value = 0;
                packet.messages.push_back(energy_read1);

                MessageSet energy_read2(MessageNumber::VAR_in_energy_produced_lifetime);
                energy_read2.value = 0;
                packet.messages.push_back(energy_read2);

                MessageSet energy_read3(MessageNumber::VAR_in_energy_produced_now);
                energy_read3.value = 0;
                packet.messages.push_back(energy_read3);

                MessageSet energy_read4(MessageNumber::LVAR_OUT_CONTROL_WATTMETER_1W_1MIN_SUM);
                energy_read4.value = 0;
                packet.messages.push_back(energy_read4);
            }
           
            
            if (request.operation)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet operation(MessageNumber::ENUM_in_operation);
                operation.value = request.operation.value() ? 1 : 0;
                packet.messages.push_back(operation);
            }
            if (request.vacation)
            {                
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet vacation(MessageNumber::ENUM_in_vacation);
                vacation.value = request.vacation.value() ? 1 : 0;
                packet.messages.push_back(vacation);
            }
            if (request.fsv3031)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv3031(MessageNumber::ENUM_in_fsv3031);
                fsv3031.value = request.fsv3031.value() ? 1 : 0;
                packet.messages.push_back(fsv3031);
            }

            if (request.fsv3041)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv3041(MessageNumber::ENUM_in_fsv3041);
                fsv3041.value = request.fsv3041.value() ? 1 : 0;
                packet.messages.push_back(fsv3041);
            }
            if (request.fsv3051)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv3051(MessageNumber::ENUM_in_fsv3051);
                fsv3051.value = request.fsv3051.value() ? 1 : 0;
                packet.messages.push_back(fsv3051);
            }
            if (request.fsv4023)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv4023(MessageNumber::ENUM_in_fsv4023);
                fsv4023.value = request.fsv4023.value() ? 1 : 0;
                packet.messages.push_back(fsv4023);
            }
            if (request.fsv4061)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv4061(MessageNumber::ENUM_in_fsv4061);
                fsv4061.value = request.fsv4061.value() ? 1 : 0;
                packet.messages.push_back(fsv4061);
            }

            if (request.fsv5022)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv5022(MessageNumber::ENUM_in_fsv5022);
                fsv5022.value = request.fsv5022.value() ? 1 : 0;
                packet.messages.push_back(fsv5022);
            }

            if (request.fsv5041)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv5041(MessageNumber::ENUM_in_fsv5041);
                fsv5041.value = request.fsv5041.value() ? 1 : 0;
                packet.messages.push_back(fsv5041);
            }

            if (request.fsv5043)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv5043(MessageNumber::ENUM_in_fsv5043);
                fsv5043.value = request.fsv5043.value() ? 1 : 0;
                packet.messages.push_back(fsv5043);
            }

            if (request.fsv5051)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv5051(MessageNumber::ENUM_in_fsv5051);
                fsv5051.value = request.fsv5051.value() ? 1 : 0;
                packet.messages.push_back(fsv5051);
            }

            if (request.fsv5081)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv5081(MessageNumber::ENUM_in_fsv5081);
                fsv5081.value = request.fsv5081.value() ? 1 : 0;
                packet.messages.push_back(fsv5081);
            }

            if (request.fsv5091)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv5091(MessageNumber::ENUM_in_fsv5091);
                fsv5091.value = request.fsv5091.value() ? 1 : 0;
                packet.messages.push_back(fsv5091);
            }

            if (request.fsv5094)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv5094(MessageNumber::ENUM_in_fsv5094);
                fsv5094.value = request.fsv5094.value() ? 1 : 0;
                packet.messages.push_back(fsv5094);
            }

            if (request.automatic_cleaning)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet automatic_cleaning(MessageNumber::ENUM_in_operation_automatic_cleaning);
                automatic_cleaning.value = request.automatic_cleaning.value() ? 1 : 0;
                packet.messages.push_back(automatic_cleaning);
            }

            if (request.water_heater_power)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet waterheaterpower(MessageNumber::ENUM_in_water_heater_power);
                waterheaterpower.value = request.water_heater_power.value() ? 1 : 0;
                packet.messages.push_back(waterheaterpower);
            }

            if (request.target_temp)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet targettemp(MessageNumber::VAR_in_temp_target_f);
                targettemp.value = request.target_temp.value() * 10.0;
                packet.messages.push_back(targettemp);
            }

            if (request.water_outlet_target)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet wateroutlettarget(MessageNumber::VAR_in_temp_water_outlet_target_f);
                wateroutlettarget.value = request.water_outlet_target.value() * 10.0;
                packet.messages.push_back(wateroutlettarget);
            }

            if (request.target_water_temp)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet targetwatertemp(MessageNumber::VAR_in_temp_water_heater_target_f);
                targetwatertemp.value = request.target_water_temp.value() * 10.0;
                packet.messages.push_back(targetwatertemp);
            }
            if (request.target_temp_zone2)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet targettemp_zone2(MessageNumber::VAR_in_temp_target_zone2);
                targettemp_zone2.value = request.target_temp_zone2.value() * 10.0;
                packet.messages.push_back(targettemp_zone2);
            }
            
            if (request.target_offset)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet targetoffset(MessageNumber::VAR_in_target_offset);
                targetoffset.value = request.target_offset.value() * 10.0;
                if (targetoffset.value < 0) {
                    targetoffset.value = 65536 + targetoffset.value;
                }
                packet.messages.push_back(targetoffset);
            }
            if (request.fsv1011)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv1011(MessageNumber::VAR_in_fsv1011);
                fsv1011.value = request.fsv1011.value() * 10.0;
                packet.messages.push_back(fsv1011);
            }
            if (request.fsv1012)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv1012(MessageNumber::VAR_in_fsv1012);
                fsv1012.value = request.fsv1012.value() * 10.0;
                packet.messages.push_back(fsv1012);
            }
            if (request.fsv1021)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv1021(MessageNumber::VAR_in_fsv1021);
                fsv1021.value = request.fsv1021.value() * 10.0;
                packet.messages.push_back(fsv1021);
            }
            if (request.fsv1022)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv1022(MessageNumber::VAR_in_fsv1022);
                fsv1022.value = request.fsv1022.value() * 10.0;
                packet.messages.push_back(fsv1022);
            }
            if (request.fsv1031)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv1031(MessageNumber::VAR_in_fsv1031);
                fsv1031.value = request.fsv1031.value() * 10.0;
                packet.messages.push_back(fsv1031);
            }
            if (request.fsv1032)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv1032(MessageNumber::VAR_in_fsv1032);
                fsv1032.value = request.fsv1032.value() * 10.0;
                packet.messages.push_back(fsv1032);
            }
            if (request.fsv1041)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv1041(MessageNumber::VAR_in_fsv1041);
                fsv1041.value = request.fsv1041.value() * 10.0;
                packet.messages.push_back(fsv1041);
            }
            if (request.fsv1042)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv1042(MessageNumber::VAR_in_fsv1042);
                fsv1042.value = request.fsv1042.value() * 10.0;
                packet.messages.push_back(fsv1042);
            }
            if (request.fsv1051)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv1051(MessageNumber::VAR_in_fsv1051);
                fsv1051.value = request.fsv1051.value() * 10.0;
                packet.messages.push_back(fsv1051);
            }
            if (request.fsv1052)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv1052(MessageNumber::VAR_in_fsv1052);
                fsv1052.value = request.fsv1052.value() * 10.0;
                packet.messages.push_back(fsv1052);
            }
            if (request.fsv1061)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv1061(MessageNumber::VAR_in_fsv1061);
                fsv1061.value = request.fsv1061.value() * 10.0;
                if (fsv1061.value < 0) {
                    fsv1061.value = 65536 + fsv1061.value;
                }
                packet.messages.push_back(fsv1061);
            }
            if (request.fsv1062)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv1062(MessageNumber::VAR_in_fsv1062);
                fsv1062.value = request.fsv1062.value() * 10.0;
                if (fsv1062.value < 0) {
                    fsv1062.value = 65536 + fsv1062.value;
                }
                packet.messages.push_back(fsv1062);
            }
            if (request.fsv5011)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv5011(MessageNumber::VAR_in_fsv5011);
                fsv5011.value = request.fsv5011.value() * 10.0;
                packet.messages.push_back(fsv5011);
            }
            if (request.fsv5012)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv5012(MessageNumber::VAR_in_fsv5012);
                fsv5012.value = request.fsv5012.value() * 10.0;
                packet.messages.push_back(fsv5012);
            }
            if (request.fsv5013)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv5013(MessageNumber::VAR_in_fsv5013);
                fsv5013.value = request.fsv5013.value() * 10.0;
                packet.messages.push_back(fsv5013);
            }
            if (request.fsv5014)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv5014(MessageNumber::VAR_in_fsv5014);
                fsv5014.value = request.fsv5014.value() * 10.0;
                packet.messages.push_back(fsv5014);
            }
            if (request.fsv5015)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv5015(MessageNumber::VAR_in_fsv5015);
                fsv5015.value = request.fsv5015.value() * 10.0;
                packet.messages.push_back(fsv5015);
            }
            if (request.fsv5016)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv5016(MessageNumber::VAR_in_fsv5016);
                fsv5016.value = request.fsv5016.value() * 10.0;
                packet.messages.push_back(fsv5016);
            }
            if (request.fsv5017)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv5017(MessageNumber::VAR_in_fsv5017);
                fsv5017.value = request.fsv5017.value() * 10.0;
                packet.messages.push_back(fsv5017);
            }
            if (request.fsv5018)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv5018(MessageNumber::VAR_in_fsv5018);
                fsv5018.value = request.fsv5018.value() * 10.0;
                packet.messages.push_back(fsv5018);
            }
            if (request.fsv5019)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv5019(MessageNumber::VAR_in_fsv5019);
                fsv5019.value = request.fsv5019.value() * 10.0;
                packet.messages.push_back(fsv5019);
            }
            if (request.fsv2011)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv2011(MessageNumber::VAR_in_fsv2011);
                fsv2011.value = request.fsv2011.value() * 10.0;
                if (fsv2011.value < 0) {
                    fsv2011.value = 65536 + fsv2011.value;
                }
                packet.messages.push_back(fsv2011);
            }


            if (request.fsv2012)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv2012(MessageNumber::VAR_in_fsv2012);
                fsv2012.value = request.fsv2012.value() * 10.0;
                packet.messages.push_back(fsv2012);
            }
            if (request.fsv2021)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv2021(MessageNumber::VAR_in_fsv2021);
                fsv2021.value = request.fsv2021.value() * 10.0;
                packet.messages.push_back(fsv2021);
            }
            if (request.fsv2022)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv2022(MessageNumber::VAR_in_fsv2022);
                fsv2022.value = request.fsv2022.value() * 10.0;
                packet.messages.push_back(fsv2022);
            }
            if (request.fsv2031)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv2031(MessageNumber::VAR_in_fsv2031);
                fsv2031.value = request.fsv2031.value() * 10.0;
                packet.messages.push_back(fsv2031);
            }
            if (request.fsv2032)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv2032(MessageNumber::VAR_in_fsv2032);
                fsv2032.value = request.fsv2032.value() * 10.0;
                packet.messages.push_back(fsv2032);
            }
            if (request.fsv2051)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv2051(MessageNumber::VAR_in_fsv2051);
                fsv2051.value = request.fsv2051.value() * 10.0;
                packet.messages.push_back(fsv2051);
            }
            if (request.fsv2052)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv2052(MessageNumber::VAR_in_fsv2052);
                fsv2052.value = request.fsv2052.value() * 10.0;
                packet.messages.push_back(fsv2052);
            }
            if (request.fsv2061)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv2061(MessageNumber::VAR_in_fsv2061);
                fsv2061.value = request.fsv2061.value() * 10.0;
                packet.messages.push_back(fsv2061);
            }
            if (request.fsv2062)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv2062(MessageNumber::VAR_in_fsv2062);
                fsv2062.value = request.fsv2062.value() * 10.0;
                packet.messages.push_back(fsv2062);
            }
            if (request.fsv2071)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv2071(MessageNumber::VAR_in_fsv2071);
                fsv2071.value = request.fsv2071.value() * 10.0;
                packet.messages.push_back(fsv2071);
            }
            if (request.fsv2072)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv2072(MessageNumber::VAR_in_fsv2072);
                fsv2072.value = request.fsv2072.value() * 10.0;
                packet.messages.push_back(fsv2072);
            }

            if (request.fsv2041)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv2041(MessageNumber::VAR_in_fsv2041);
                fsv2041.value = request.fsv2041.value();
                packet.messages.push_back(fsv2041);
            }

            if (request.fsv2081)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv2081(MessageNumber::VAR_in_fsv2081);
                fsv2081.value = request.fsv2081.value();
                packet.messages.push_back(fsv2081);
            }

            if (request.fsv2091)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv2091(MessageNumber::VAR_in_fsv2091);
                fsv2091.value = request.fsv2091.value();
                packet.messages.push_back(fsv2091);
            }

            if (request.fsv2092)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv2092(MessageNumber::VAR_in_fsv2092);
                fsv2092.value = request.fsv2092.value();
                packet.messages.push_back(fsv2092);
            }

            if (request.fsv2093)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv2093(MessageNumber::VAR_in_fsv2093);
                fsv2093.value = request.fsv2093.value();
                packet.messages.push_back(fsv2093);
            }

            if (request.fsv3011)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv3011(MessageNumber::VAR_in_fsv3011);
                fsv3011.value = request.fsv3011.value();
                packet.messages.push_back(fsv3011);
            }

            if (request.fsv3042)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv3042(MessageNumber::VAR_in_fsv3042);
                fsv3042.value = request.fsv3042.value();
                packet.messages.push_back(fsv3042);
            }

            if (request.fsv3043)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv3043(MessageNumber::VAR_in_fsv3043);
                fsv3043.value = request.fsv3043.value();
                packet.messages.push_back(fsv3043);
            }

            if (request.fsv3045)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv3045(MessageNumber::VAR_in_fsv3045);
                fsv3045.value = request.fsv3045.value();
                packet.messages.push_back(fsv3045);
            }

            if (request.fsv3046)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv3046(MessageNumber::VAR_in_fsv3046);
                fsv3046.value = request.fsv3046.value();
                packet.messages.push_back(fsv3046);
            }

            if (request.fsv3061)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv3061(MessageNumber::VAR_in_fsv3061);
                fsv3061.value = request.fsv3061.value();
                packet.messages.push_back(fsv3061);
            }
            
            if (request.fsv3021) 
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv3021(MessageNumber::VAR_in_fsv3021); 
                fsv3021.value = request.fsv3021.value() * 10.0; 
                packet.messages.push_back(fsv3021); 

            }

            if (request.fsv3022) 
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv3022(MessageNumber::VAR_in_fsv3022); 
                fsv3022.value = request.fsv3022.value() * 10.0; 
                packet.messages.push_back(fsv3022); 
            }

            if (request.fsv3023) 
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv3023(MessageNumber::VAR_in_fsv3023); 
                fsv3023.value = request.fsv3023.value() * 10.0; 
                packet.messages.push_back(fsv3023); 
            }

            if (request.fsv3024) 
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv3024(MessageNumber::VAR_in_fsv3024); 
                fsv3024.value = request.fsv3024.value(); 
                packet.messages.push_back(fsv3024); 
            }

            if (request.fsv3025) 
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv3025(MessageNumber::VAR_in_fsv3025); 
                fsv3025.value = request.fsv3025.value(); 
                packet.messages.push_back(fsv3025); 
            }

            if (request.fsv3026) 
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv3026(MessageNumber::VAR_in_fsv3026); 
                fsv3026.value = request.fsv3026.value(); 
                packet.messages.push_back(fsv3026); 
            }

            if (request.fsv3032) 
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv3032(MessageNumber::VAR_in_fsv3032); 
                fsv3032.value = request.fsv3032.value(); 
                packet.messages.push_back(fsv3032); 
            }

            if (request.fsv3033) 
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv3033(MessageNumber::VAR_in_fsv3033); 
                fsv3033.value = request.fsv3033.value() * 10.0; 
                packet.messages.push_back(fsv3033); 
            }

            if (request.fsv3044) 
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv3044(MessageNumber::VAR_in_fsv3044); 
                fsv3044.value = request.fsv3044.value() * 10.0; 
                packet.messages.push_back(fsv3044); 
            }

            if (request.fsv3052) 
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);

                MessageSet fsv3052(MessageNumber::VAR_in_fsv3052); 
                fsv3052.value = request.fsv3052.value(); 
                packet.messages.push_back(fsv3052); 
            }

            if (request.fsv3071) 
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv3071(MessageNumber::VAR_in_fsv3071); 
                fsv3071.value = request.fsv3071.value(); 
                packet.messages.push_back(fsv3071); 
            }

            if (request.fsv3081) 
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv3081(MessageNumber::VAR_in_fsv3081); 
                fsv3081.value = request.fsv3081.value(); 
                packet.messages.push_back(fsv3081); 
            }

            if (request.fsv3082) 
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv3082(MessageNumber::VAR_in_fsv3082); 
                fsv3082.value = request.fsv3082.value(); 
                packet.messages.push_back(fsv3082); 
            }

            if (request.fsv3083) 
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv3083(MessageNumber::VAR_in_fsv3083); 
                fsv3083.value = request.fsv3083.value(); 
                packet.messages.push_back(fsv3083); 
            }

            if (request.fsv4011)  
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv4011(MessageNumber::VAR_in_fsv4011);  
                fsv4011.value = request.fsv4011.value();  
                packet.messages.push_back(fsv4011);  
            }

            if (request.fsv4012)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);

                MessageSet fsv4012(MessageNumber::VAR_in_fsv4012);
                fsv4012.value = request.fsv4012.value() * 10.0;
                if (fsv4012.value < 0) {
                    fsv4012.value = 65536 + fsv4012.value;
                }
                packet.messages.push_back(fsv4012);

            }

            if (request.fsv4013)  
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv4013(MessageNumber::VAR_in_fsv4013);  
                fsv4013.value = request.fsv4013.value() * 10.0;  
                packet.messages.push_back(fsv4013);  
            }

            if (request.fsv4021)  
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv4021(MessageNumber::VAR_in_fsv4021);  
                fsv4021.value = request.fsv4021.value();  
                packet.messages.push_back(fsv4021);  
            }

            if (request.fsv4022)  
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv4022(MessageNumber::VAR_in_fsv4022);  
                fsv4022.value = request.fsv4022.value();  
                packet.messages.push_back(fsv4022);  
            }

            if (request.fsv4024)  
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv4024(MessageNumber::VAR_in_fsv4024);
                fsv4024.value = request.fsv4024.value() * 10.0;
                if (fsv4024.value < 0) {
                    fsv4024.value = 65536 + fsv4024.value;
                }
                packet.messages.push_back(fsv4024);
            }

            if (request.fsv4025)  
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv4025(MessageNumber::VAR_in_fsv4025);  
                fsv4025.value = request.fsv4025.value() * 10.0;  
                packet.messages.push_back(fsv4025);  
            }

            if (request.fsv4031)  
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv4031(MessageNumber::VAR_in_fsv4031);  
                fsv4031.value = request.fsv4031.value();  
                packet.messages.push_back(fsv4031);  
            }

            if (request.fsv4032)  
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv4032(MessageNumber::VAR_in_fsv4032);  
                fsv4032.value = request.fsv4032.value();  
                packet.messages.push_back(fsv4032);  
            }

            if (request.fsv4033)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv4033(MessageNumber::VAR_in_fsv4033);
                fsv4033.value = request.fsv4033.value() * 10.0;
                if (fsv4033.value < 0) {
                    fsv4033.value = 65536 + fsv4033.value;
                }
                packet.messages.push_back(fsv4033);
            }

            if (request.fsv4041)  
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv4041(MessageNumber::VAR_in_fsv4041);  
                fsv4041.value = request.fsv4041.value();  
                packet.messages.push_back(fsv4041);  
            }

            if (request.fsv4042)  
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv4042(MessageNumber::VAR_in_fsv4042);  
                fsv4042.value = request.fsv4042.value() * 10.0;  
                packet.messages.push_back(fsv4042);  
            }

            if (request.fsv4043)  
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv4043(MessageNumber::VAR_in_fsv4043);  
                fsv4043.value = request.fsv4043.value() * 10.0;  
                packet.messages.push_back(fsv4043);  
            }

            if (request.fsv4044)  
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv4044(MessageNumber::VAR_in_fsv4044);  
                fsv4044.value = request.fsv4044.value();  
                packet.messages.push_back(fsv4044);  
            }

            if (request.fsv4045) 
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv4045(MessageNumber::VAR_in_fsv4045); 
                fsv4045.value = request.fsv4045.value(); 
                packet.messages.push_back(fsv4045); 
            }

            if (request.fsv4046) 
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv4046(MessageNumber::VAR_in_fsv4046); 
                fsv4046.value = request.fsv4046.value(); 
                packet.messages.push_back(fsv4046); 
            }

            if (request.fsv4051)  
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);

                MessageSet fsv4051(MessageNumber::VAR_in_fsv4051);  
                fsv4051.value = request.fsv4051.value();  
                packet.messages.push_back(fsv4051);  
            }

            if (request.fsv4052)  
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv4052(MessageNumber::VAR_in_fsv4052);  
                fsv4052.value = request.fsv4052.value() * 10.0;  
                packet.messages.push_back(fsv4052);  
            }

            if (request.fsv4053)  
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv4053(MessageNumber::VAR_in_fsv4053);  
                fsv4053.value = request.fsv4053.value();  
                packet.messages.push_back(fsv4053);  
            }


            if (request.fsv5021)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv5021(MessageNumber::VAR_in_fsv5021);
                fsv5021.value = request.fsv5021.value() * 10.0;
                if (fsv5021.value < 0) {
                    fsv5021.value = 65536 + fsv5021.value;
                }
                packet.messages.push_back(fsv5021);
            }

            if (request.fsv5023)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv5023(MessageNumber::VAR_in_fsv5023);
                fsv5023.value = request.fsv5023.value() * 10.0;
                packet.messages.push_back(fsv5023);
            }

            if (request.fsv5042)  
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv5042(MessageNumber::VAR_in_fsv5042);  
                fsv5042.value = request.fsv5042.value();  
                packet.messages.push_back(fsv5042);  
            }

            if (request.fsv5082)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv5082(MessageNumber::VAR_in_fsv5082);
                fsv5082.value = request.fsv5082.value() * 10.0;
                packet.messages.push_back(fsv5082);
            }

            if (request.fsv5083)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv5083(MessageNumber::VAR_in_fsv5083);
                fsv5083.value = request.fsv5083.value() * 10.0;
                packet.messages.push_back(fsv5083);
            }

            if (request.fsv5092)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv5092(MessageNumber::VAR_in_fsv5092);
                fsv5092.value = request.fsv5092.value() * 10.0;
                packet.messages.push_back(fsv5092);
            }

            if (request.fsv5093)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fsv5093(MessageNumber::VAR_in_fsv5093);
                fsv5093.value = request.fsv5093.value() * 10.0;
                packet.messages.push_back(fsv5093);
            }





            if (request.fan_mode)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet fanmode(MessageNumber::ENUM_in_fan_mode);
                fanmode.value = fanmode_to_nasa_fanmode(request.fan_mode.value());
                packet.messages.push_back(fanmode);
            }

            if (request.alt_mode)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet altmode(MessageNumber::ENUM_in_alt_mode);
                altmode.value = request.alt_mode.value();
                packet.messages.push_back(altmode);
            }

            if (request.swing_mode)
            {
                packet = Packet::createa_partial(Address::parse(address), DataType::Request);
                MessageSet hl_swing(MessageNumber::ENUM_in_louver_hl_swing);
                hl_swing.value = static_cast<uint8_t>(request.swing_mode.value()) & 1;
                packet.messages.push_back(hl_swing);

                MessageSet lr_swing(MessageNumber::ENUM_in_louver_lr_swing);
                lr_swing.value = (static_cast<uint8_t>(request.swing_mode.value()) >> 1) & 1;
                packet.messages.push_back(lr_swing);
            }

            if (packet.messages.size() == 0)
                return;

            ESP_LOGW(TAG, "publish packet %s", packet.to_string().c_str());

            /* out.push_back(packet); */

            auto data = packet.encode();
            target->publish_data(data);

            sent_packets.push_back({packet, 0, millis()});
        }



        Mode operation_mode_to_mode(int value)
        {
            switch (value)
            {
            case 0:
                return Mode::Auto;
            case 1:
                return Mode::Cool;
            case 2:
                return Mode::Dry;
            case 3:
                return Mode::Fan;
            case 4:
                return Mode::Heat;
                // case 21:  Cool Storage
                // case 24: Hot Water
            default:
                return Mode::Unknown;
            }
        }

        WaterHeaterMode water_heater_mode_to_waterheatermode(int value)
        {
            switch (value)
            {
            case 0:
                return WaterHeaterMode::Eco;
            case 1:
                return WaterHeaterMode::Standard;
            case 2:
                return WaterHeaterMode::Power;
            case 3:
                return WaterHeaterMode::Force;
            default:
                return WaterHeaterMode::Unknown;
            }
        }

        FanMode fan_mode_real_to_fanmode(int value)
        {
            switch (value)
            {
            case 1: // Low
                return FanMode::Low;
            case 2: // Mid
                return FanMode::Mid;
            case 3: // High
                return FanMode::High;
            case 4: // Turbo
                return FanMode::Turbo;
            case 10: // AutoLow
            case 11: // AutoMid
            case 12: // AutoHigh
            case 13: // UL    - Windfree?
            case 14: // LL    - Auto?
            case 15: // HH
                return FanMode::Auto;
            case 254:
                return FanMode::Off;
            case 16: // Speed
            case 17: // NaturalLow
            case 18: // NaturalMid
            case 19: // NaturalHigh
            default:
                return FanMode::Unknown;
            }
        }

        void process_messageset(std::string source, std::string dest, MessageSet &message, MessageTarget *target)
        {
            if (debug_mqtt_connected())
            {
                static const std::string topic_prefix = "samsung_ac/nasa/";
                std::string topic_suffix;
                std::string payload;

                if (static_cast<int>(message.messageNumber) != 0)
                {
                    topic_suffix = long_to_hex((uint16_t)message.messageNumber);
                    payload = std::to_string(message.value);
                }
                else
                {
                    topic_suffix.clear();
                    payload.clear();
                }

                switch (message.type)
                {
                case MessageSetType::Enum:
                    debug_mqtt_publish(topic_prefix + "enum/" + topic_suffix, payload);
                    break;
                case MessageSetType::Variable:
                    debug_mqtt_publish(topic_prefix + "var/" + topic_suffix, payload);
                    break;
                case MessageSetType::LongVariable:
                    debug_mqtt_publish(topic_prefix + "var_long/" + topic_suffix, payload);
                    break;
                default:
                    break;
                }
            }

            target->set_custom_sensor(source, (uint16_t)message.messageNumber, (float)message.value);

            switch (message.messageNumber)
            {
            case MessageNumber::VAR_in_temp_room_f: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_temp_room_f, temp, source, dest);
                target->set_room_temperature(source, temp);
                break;
            }
            case MessageNumber::VAR_in_current_temp_zone1: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_current_temp_zone1, temp, source, dest);
                target->set_current_temp_zone1(source, temp);
                break;
            }
            case MessageNumber::VAR_in_current_temp_zone2: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_current_temp_zone2, temp, source, dest);
                target->set_current_temp_zone2(source, temp);
                break;
            }
            case MessageNumber::VAR_in_water_temperature_out: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_water_temperature_out, temp, source, dest);
                target->set_water_temperature_out(source, temp);
                break;
            }
            case MessageNumber::VAR_out_discharge_temp: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_out_discharge_temp, temp, source, dest);
                target->set_discharge_temp(source, temp);
                break;
            }
            case MessageNumber::VAR_in_water_law_target: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_water_law_target, temp, source, dest);
                target->set_water_law_target(source, temp);
                break;
            }
            case MessageNumber::VAR_out_sensor_tw1: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_out_sensor_tw1, temp, source, dest);
                target->set_sensor_tw1(source, temp);
                break;
            }
            case MessageNumber::VAR_out_sat_temp_high_pressure: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_out_sat_temp_high_pressure, temp, source, dest);
                target->set_sat_temp_high_pressure(source, temp);
                break;
            }
            case MessageNumber::VAR_out_sat_temp_low_pressure: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_out_sat_temp_low_pressure, temp, source, dest);
                target->set_sat_temp_low_pressure(source, temp);
                break;
            }
            case MessageNumber::VAR_out_sensor_tw2: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_out_sensor_tw2, temp, source, dest);
                target->set_sensor_tw2(source, temp);
                break;
            }
            case MessageNumber::VAR_in_water_pressure: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_water_pressure, temp, source, dest);
                target->set_water_pressure(source, temp);
                break;
            }
            case MessageNumber::VAR_in_filter_warning: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_filter_warning, temp, source, dest);
                target->set_filter_warning(source, temp);
                break;
            }
            case MessageNumber::VAR_in_filter_clean: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_filter_clean, temp, source, dest);
                target->set_filter_clean(source, temp);
                break;
            }
            case MessageNumber::VAR_in_temp_mixing_valve: // unit = 'Celsius' from XML
            {
                double temp = (double)((int16_t)message.value) / (double)10;
                LOG_MESSAGE(VAR_in_temp_mixing_valve, temp, source, dest);
                target->set_temp_mixing_valve(source, temp);
                break;
            }
            case MessageNumber::VAR_in_3way_valve: // unit = 'Celsius' from XML
            {
                int temp = (int)message.value;
                LOG_MESSAGE(VAR_in_3way_valve, temp, source, dest);
                target->set_3way_valve(source, temp);
                break;
            }
            case MessageNumber::VAR_in_2way_valve: // unit = 'Celsius' from XML
            {
                int temp = (int)message.value;
                LOG_MESSAGE(VAR_in_2way_valve, temp, source, dest);
                target->set_2way_valve(source, temp);
                break;
            }
            case MessageNumber::VAR_in_waterflow: 
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_waterflow, temp, source, dest);
                target->set_waterflow(source, temp);
                break;
            }
            case MessageNumber::VAR_out_coolant: 
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_out_coolant, temp, source, dest);
                target->set_coolant(source, temp);
                break;
            }
            case MessageNumber::VAR_out_compressor_frequency: 
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_out_compressor_frequency, temp, source, dest);
                target->set_compressor_frequency(source, temp);
                break;
            }
            case MessageNumber::VAR_out_compressor_frequency_order: 
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_out_compressor_frequency_order, temp, source, dest);
                target->set_compressor_frequency_order(source, temp);
                break;
            }
            case MessageNumber::VAR_out_sensor_highpress: 
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_out_sensor_highpress, temp, source, dest);
                target->set_out_highpress(source, temp);
                break;
            }
            case MessageNumber::VAR_out_sensor_lowpress: 
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_out_sensor_lowpress, temp, source, dest);
                target->set_out_lowpress(source, temp);
                break;
            }
            case MessageNumber::VAR_out_compressor_frequency_target: 
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_out_compressor_frequency_target, temp, source, dest);
                target->set_compressor_frequency_target(source, temp);
                break;
            }
            case MessageNumber::VAR_in_energy_produced_lifetime: 
            {
                double temp = (double)message.value / (double)1000;
                LOG_MESSAGE(VAR_in_energy_produced_lifetime, temp, source, dest);
                target->set_energy_produced_lifetime(source, temp);
                break;
            }
            case MessageNumber::VAR_in_energy_produced_now: 
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_energy_produced_now, temp, source, dest);
                target->set_energy_produced_now(source, temp);
                break;
            }
            case MessageNumber::VAR_out_base_heater: 
            {
                int temp = (int)message.value;
                LOG_MESSAGE(VAR_out_base_heater, temp, source, dest);
                target->set_base_heater(source, temp);
                break;
            }
            case MessageNumber::VAR_in_backup_heater: 
            {
                int temp = (int)message.value;
                LOG_MESSAGE(VAR_in_backup_heater, temp, source, dest);
                target->set_backup_heater(source, temp);
                break;
            }
            case MessageNumber::VAR_in_booster_heater: 
            {
                int temp = (int)message.value;
                LOG_MESSAGE(VAR_in_booster_heater, temp, source, dest);
                target->set_booster_heater(source, temp);
                break;
            }
            case MessageNumber::VAR_in_service: 
            {
                int temp = (int)message.value;
                LOG_MESSAGE(VAR_in_service, temp, source, dest);
                target->set_service(source, temp);
                break;
            }
            case MessageNumber::VAR_out_deice_mode: 
            {
                int temp = (int)message.value;
                LOG_MESSAGE(VAR_out_deice_mode, temp, source, dest);
                target->set_deice_mode(source, temp);
                break;
            }
            case MessageNumber::VAR_out_compressor_status: 
            {
                int temp = (int)message.value;
                LOG_MESSAGE(VAR_out_compressor_status, temp, source, dest);
                target->set_compressor_status(source, temp);
                break;
            }
            case MessageNumber::ENUM_IN_STATE_WATER_PUMP: 
            {
                int temp = (int)message.value;
                LOG_MESSAGE(ENUM_IN_STATE_WATER_PUMP, temp, source, dest);
                target->set_water_pump(source, temp);
                break;
            }
            case MessageNumber::VAR_in_operation_mode_real: 
            {
                int temp = (int)message.value;
                LOG_MESSAGE(VAR_in_operation_mode_real, temp, source, dest);
                target->set_operation_mode_real(source, temp);
                break;
            }
            case MessageNumber::VAR_out_evi_bypass_valve: 
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_out_evi_bypass_valve, temp, source, dest);
                target->set_evi_bypass_valve(source, temp);
                break;
            }
            case MessageNumber::VAR_out_operation_mode_ext: 
            {
                int temp = (int)message.value;
                LOG_MESSAGE(VAR_out_operation_mode_ext, temp, source, dest);
                target->set_operation_mode_ext(source, temp);
                break;
            }
            case MessageNumber::VAR_in_deice_status: 
            {
                int temp = (int)message.value;
                LOG_MESSAGE(VAR_in_deice_status, temp, source, dest);
                target->set_deice_status(source, temp);
                break;
            }


            case MessageNumber::VAR_in_temp_target_f: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_temp_target_f, temp, source, dest);
                target->set_target_temperature(source, temp);
                break;
            }
            case MessageNumber::VAR_in_temp_water_outlet_target_f: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_temp_water_outlet_target_f, temp, source, dest);
                target->set_water_outlet_target(source, temp);
                break;
            }
            case MessageNumber::VAR_in_temp_water_heater_target_f: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_temp_water_heater_target_f, temp, source, dest);
                target->set_target_water_temperature(source, temp);
                break;
            }
            case MessageNumber::VAR_in_temp_target_zone2: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_temp_target_zone2, temp, source, dest);
                target->set_target_temperature_zone2(source, temp);
                break;
            }
            case MessageNumber::VAR_in_fsv1012: // unit = 'Celsius' from XML
                {
                    double temp = (double)message.value / (double)10;
                    LOG_MESSAGE(VAR_in_fsv1012, temp, source, dest);
                    target->set_fsv1012(source, temp);
                    break;
                }
            case MessageNumber::VAR_in_fsv1021: // unit = 'Celsius' from XML
                {
                    double temp = (double)message.value / (double)10;
                    LOG_MESSAGE(VAR_in_fsv1021, temp, source, dest);
                    target->set_fsv1021(source, temp);
                    break;
                }
            case MessageNumber::VAR_in_fsv1022: // unit = 'Celsius' from XML
                {
                    double temp = (double)message.value / (double)10;
                    LOG_MESSAGE(VAR_in_fsv1022, temp, source, dest);
                    target->set_fsv1022(source, temp);
                    break;
                }
            case MessageNumber::VAR_in_fsv1031: // unit = 'Celsius' from XML
                {
                    double temp = (double)message.value / (double)10;
                    LOG_MESSAGE(VAR_in_fsv1031, temp, source, dest);
                    target->set_fsv1031(source, temp);
                    break;
                }
            case MessageNumber::VAR_in_fsv1032: // unit = 'Celsius' from XML
                {
                    double temp = (double)message.value / (double)10;
                    LOG_MESSAGE(VAR_fsv1032, temp, source, dest);
                    target->set_fsv1032(source, temp);
                    break;
                }
            case MessageNumber::VAR_in_fsv1041: // unit = 'Celsius' from XML
                {
                    double temp = (double)message.value / (double)10;
                    LOG_MESSAGE(VAR_in_fsv1041, temp, source, dest);
                    target->set_fsv1041(source, temp);
                    break;
                }
            case MessageNumber::VAR_in_fsv1042: // unit = 'Celsius' from XML
                {
                    double temp = (double)message.value / (double)10;
                    LOG_MESSAGE(VAR_in_fsv1042, temp, source, dest);
                    target->set_fsv1042(source, temp);
                    break;
                }
            case MessageNumber::VAR_in_fsv1051: // unit = 'Celsius' from XML
                {
                    double temp = (double)message.value / (double)10;
                    LOG_MESSAGE(VAR_in_fsv1051, temp, source, dest);
                    target->set_fsv1051(source, temp);
                    break;
                }
            case MessageNumber::VAR_in_fsv1052: // unit = 'Celsius' from XML
                {
                    double temp = (double)message.value / (double)10;
                    LOG_MESSAGE(VAR_in_fsv1052, temp, source, dest);
                    target->set_fsv1052(source, temp);
                    break;
                }
            case MessageNumber::VAR_in_fsv1061: // unit = 'Celsius' from XML
                {
                double temp = (double)((int16_t)message.value) / (double)10;
                LOG_MESSAGE(VAR_in_fsv1061, temp, source, dest);
                target->set_fsv1061(source, temp);
                break;
                }
            case MessageNumber::VAR_in_fsv1062: // unit = 'Celsius' from XML
                {
                double temp = (double)((int16_t)message.value) / (double)10;
                LOG_MESSAGE(VAR_in_fsv1062, temp, source, dest);
                target->set_fsv1062(source, temp);
                break;
                }
            case MessageNumber::VAR_in_fsv5011: // unit = 'Celsius' from XML
                {
                    double temp = (double)message.value / (double)10;
                    LOG_MESSAGE(VAR_in_fsv5011, temp, source, dest);
                    target->set_fsv5011(source, temp);
                    break;
                }
            case MessageNumber::VAR_in_fsv5012: // unit = 'Celsius' from XML
                {
                    double temp = (double)message.value / (double)10;
                    LOG_MESSAGE(VAR_in_fsv5012, temp, source, dest);
                    target->set_fsv5012(source, temp);
                    break;
                }
            case MessageNumber::VAR_in_fsv5013: // unit = 'Celsius' from XML
                {
                    double temp = (double)message.value / (double)10;
                    LOG_MESSAGE(VAR_in_fsv5013, temp, source, dest);
                    target->set_fsv5013(source, temp);
                    break;
                }
            case MessageNumber::VAR_in_fsv5014: // unit = 'Celsius' from XML
                {
                    double temp = (double)message.value / (double)10;
                    LOG_MESSAGE(VAR_in_fsv5014, temp, source, dest);
                    target->set_fsv5014(source, temp);
                    break;
                }
            case MessageNumber::VAR_in_fsv5015: // unit = 'Celsius' from XML
                {
                    double temp = (double)message.value / (double)10;
                    LOG_MESSAGE(VAR_in_fsv5015, temp, source, dest);
                    target->set_fsv5015(source, temp);
                    break;
                }
            case MessageNumber::VAR_in_fsv5016: // unit = 'Celsius' from XML
                {
                    double temp = (double)message.value / (double)10;
                    LOG_MESSAGE(VAR_in_fsv5016, temp, source, dest);
                    target->set_fsv5016(source, temp);
                    break;
                }
            case MessageNumber::VAR_in_fsv5017: // unit = 'Celsius' from XML
                {
                    double temp = (double)message.value / (double)10;
                    LOG_MESSAGE(VAR_in_fsv5017, temp, source, dest);
                    target->set_fsv5017(source, temp);
                    break;
                }
            case MessageNumber::VAR_in_fsv5018: // unit = 'Celsius' from XML
                {
                    double temp = (double)message.value / (double)10;
                    LOG_MESSAGE(VAR_in_fsv5018, temp, source, dest);
                    target->set_fsv5018(source, temp);
                    break;
                }
            case MessageNumber::VAR_in_fsv5019: // unit = 'Celsius' from XML
                {
                    double temp = (double)message.value / (double)10;
                    LOG_MESSAGE(VAR_in_fsv5019, temp, source, dest);
                    target->set_fsv5019(source, temp);
                    break;
                }
            


            case MessageNumber::VAR_in_target_offset: // unit = 'Celsius' from XML
            {
                double temp = (double)((int16_t)message.value) / (double)10;
                LOG_MESSAGE(VAR_in_target_offset, temp, source, dest);
                target->set_target_offset(source, temp);
                break;
            }
            case MessageNumber::VAR_in_fsv1011: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv1011, temp, source, dest);
                target->set_fsv1011(source, temp);
                break;
            }
            case MessageNumber::VAR_in_fsv2011: // unit = 'Celsius' from XML
            {
                double temp = (double)(int16_t)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv2011, temp, source, dest);
                target->set_fsv2011(source, temp);
                break;
            }
            case MessageNumber::VAR_in_fsv2012: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv2012, temp, source, dest);
                target->set_fsv2012(source, temp);
                break;
            }
            case MessageNumber::VAR_in_fsv2021: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv2021, temp, source, dest);
                target->set_fsv2021(source, temp);
                break;
            }
            case MessageNumber::VAR_in_fsv2022: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv2022, temp, source, dest);
                target->set_fsv2022(source, temp);
                break;
            }
            case MessageNumber::VAR_in_fsv2031: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv2031, temp, source, dest);
                target->set_fsv2031(source, temp);
                break;
            }
            case MessageNumber::VAR_in_fsv2032: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv2032, temp, source, dest);
                target->set_fsv2032(source, temp);
                break;
            }
            case MessageNumber::VAR_in_fsv2051: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv2051, temp, source, dest);
                target->set_fsv2051(source, temp);
                break;
            }
            case MessageNumber::VAR_in_fsv2052: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv2052, temp, source, dest);
                target->set_fsv2052(source, temp);
                break;
            }
            case MessageNumber::VAR_in_fsv2061: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv2061, temp, source, dest);
                target->set_fsv2061(source, temp);
                break;
            }
            case MessageNumber::VAR_in_fsv2062: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv2062, temp, source, dest);
                target->set_fsv2062(source, temp);
                break;
            }
            case MessageNumber::VAR_in_fsv2071: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv2071, temp, source, dest);
                target->set_fsv2071(source, temp);
                break;
            }
            case MessageNumber::VAR_in_fsv2072: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv2072, temp, source, dest);
                target->set_fsv2072(source, temp);
                break;
            }
            case MessageNumber::VAR_in_fsv2041: 
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv2041, temp, source, dest);
                target->set_fsv2041(source, temp);
                break;
            }
            case MessageNumber::VAR_in_fsv2081: 
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv2081, temp, source, dest);
                target->set_fsv2081(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv2091: 
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv2091, temp, source, dest);
                target->set_fsv2091(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv2092: 
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv2092, temp, source, dest);
                target->set_fsv2092(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv2093: 
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv2093, temp, source, dest);
                target->set_fsv2093(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv3011: 
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv3011, temp, source, dest);
                target->set_fsv3011(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv3042: 
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv3042, temp, source, dest);
                target->set_fsv3042(source, temp);
                break;
            }
            case MessageNumber::VAR_in_fsv3043: 
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv3043, temp, source, dest);
                target->set_fsv3043(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv3045: 
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv3045, temp, source, dest);
                target->set_fsv3045(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv3046: 
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv3046, temp, source, dest);
                target->set_fsv3046(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv3061: 
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv3061, temp, source, dest);
                target->set_fsv3061(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv3021: // unit = 'Celsius'
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv3021, temp, source, dest);
                target->set_fsv3021(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv3022: // unit = 'Celsius'
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv3022, temp, source, dest);
                target->set_fsv3022(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv3023: // unit = 'Celsius'
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv3023, temp, source, dest);
                target->set_fsv3023(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv3024:
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv3024, temp, source, dest);
                target->set_fsv3024(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv3025:
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv3025, temp, source, dest);
                target->set_fsv3025(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv3026:
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv3026, temp, source, dest);
                target->set_fsv3026(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv3032:
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv3032, temp, source, dest);
                target->set_fsv3032(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv3033: // unit = 'Celsius'
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv3033, temp, source, dest);
                target->set_fsv3033(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv3044: // unit = 'Celsius'
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv3044, temp, source, dest);
                target->set_fsv3044(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv3052:
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv3052, temp, source, dest);
                target->set_fsv3052(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv3071:
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv3071, temp, source, dest);
                target->set_fsv3071(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv3081:
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv3081, temp, source, dest);
                target->set_fsv3081(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv3082:
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv3082, temp, source, dest);
                target->set_fsv3082(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv3083:
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv3083, temp, source, dest);
                target->set_fsv3083(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv4011:
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv4011, temp, source, dest); 
                target->set_fsv4011(source, temp); 
                break;
            }

            case MessageNumber::VAR_in_fsv4012: // unit = 'Celsius' from XML
            {
                double temp = (double)(int16_t)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv4012, temp, source, dest);
                target->set_fsv4012(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv4013: // unit = 'Celsius' from XML 
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv4013, temp, source, dest); 
                target->set_fsv4013(source, temp); 
                break;
            }

            case MessageNumber::VAR_in_fsv4021:
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv4021, temp, source, dest); 
                target->set_fsv4021(source, temp); 
                break;
            }

            case MessageNumber::VAR_in_fsv4022:
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv4022, temp, source, dest); 
                target->set_fsv4022(source, temp); 
                break;
            }
            case MessageNumber::VAR_in_fsv4024:
            {
                double temp = (double)(int16_t)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv4024, temp, source, dest);
                target->set_fsv4024(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv4025: // unit = 'Celsius' from XML 
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv4025, temp, source, dest); 
                target->set_fsv4025(source, temp); 
                break;
            }

            case MessageNumber::VAR_in_fsv4031:
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv4031, temp, source, dest); 
                target->set_fsv4031(source, temp); 
                break;
            }

            case MessageNumber::VAR_in_fsv4032:
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv4032, temp, source, dest); 
                target->set_fsv4032(source, temp); 
                break;
            }

            case MessageNumber::VAR_in_fsv4033: // unit = 'Celsius' from XML
            {
                double temp = (double)(int16_t)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv4033, temp, source, dest);
                target->set_fsv4033(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv4041:
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv4041, temp, source, dest); 
                target->set_fsv4041(source, temp); 
                break;
            }

            case MessageNumber::VAR_in_fsv4042: // unit = 'Celsius' from XML 
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv4042, temp, source, dest); 
                target->set_fsv4042(source, temp); 
                break;
            }

            case MessageNumber::VAR_in_fsv4043: // unit = 'Celsius' from XML 
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv4043, temp, source, dest); 
                target->set_fsv4043(source, temp); 
                break;
            }

            case MessageNumber::VAR_in_fsv4044:
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv4044, temp, source, dest); 
                target->set_fsv4044(source, temp); 
                break;
            }

            case MessageNumber::VAR_in_fsv4045:
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv4045, temp, source, dest);
                target->set_fsv4045(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv4046:
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv4046, temp, source, dest);
                target->set_fsv4046(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv4051:
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv4051, temp, source, dest); 
                target->set_fsv4051(source, temp); 
                break;
            }

            case MessageNumber::VAR_in_fsv4052: // unit = 'Celsius' from XML 
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv4052, temp, source, dest); 
                target->set_fsv4052(source, temp); 
                break;
            }

            case MessageNumber::VAR_in_fsv4053:
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv4053, temp, source, dest); 
                target->set_fsv4053(source, temp); 
                break;
            }

            case MessageNumber::VAR_in_fsv5021: // unit = 'Celsius' from XML
            {
                double temp = (double)(int16_t)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv5021, temp, source, dest);
                target->set_fsv5021(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv5023: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv5023, temp, source, dest);
                target->set_fsv5023(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv5042:
            {
                double temp = (double)message.value;
                LOG_MESSAGE(VAR_in_fsv5042, temp, source, dest); 
                target->set_fsv5042(source, temp); 
                break;
            }

            case MessageNumber::VAR_in_fsv5082: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv5082, temp, source, dest);
                target->set_fsv5082(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv5083: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv5083, temp, source, dest);
                target->set_fsv5083(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv5092: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv5092, temp, source, dest);
                target->set_fsv5092(source, temp);
                break;
            }

            case MessageNumber::VAR_in_fsv5093: // unit = 'Celsius' from XML
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_in_fsv5093, temp, source, dest);
                target->set_fsv5093(source, temp);
                break;
            }











            case MessageNumber::ENUM_in_state_humidity_percent:
            {
                LOG_MESSAGE(ENUM_in_state_humidity_percent, (double)message.value, source, dest);
                break;
            }
            case MessageNumber::ENUM_in_operation_power:
            {
                LOG_MESSAGE(ENUM_in_operation_power, (double)message.value, source, dest);
                target->set_power(source, message.value != 0);
                break;
            }
            case MessageNumber::ENUM_in_operation_power_zone2:
            {
                LOG_MESSAGE(ENUM_in_operation_power_zone2, (double)message.value, source, dest);
                target->set_power_zone2(source, message.value != 0);
                break;
            }

            case MessageNumber::ENUM_in_main_switch:
            {
                LOG_MESSAGE(ENUM_in_main_switch, (double)message.value, source, dest);
                target->set_main_switch(source, message.value != 0);
                break;
            }
            case MessageNumber::ENUM_in_quiet_mode:
            {
                LOG_MESSAGE(ENUM_in_quiet_mode, (double)message.value, source, dest);
                target->set_quiet_mode(source, message.value != 0);
                break;
            }
            case MessageNumber::ENUM_in_operation:
            {
                LOG_MESSAGE(ENUM_in_operation, (double)message.value, source, dest);
                target->set_operation(source, message.value != 0);
                break;
            }
            case MessageNumber::ENUM_in_vacation:
            {
                LOG_MESSAGE(ENUM_in_vacation, (double)message.value, source, dest);
                target->set_vacation(source, message.value != 0);
                break;
            }
            case MessageNumber::ENUM_in_fsv3031:
            {
                LOG_MESSAGE(ENUM_in_fsv3031, (double)message.value, source, dest);
                target->set_fsv3031(source, message.value != 0);
                break;
            }
            case MessageNumber::ENUM_in_fsv3041:
            {
                LOG_MESSAGE(ENUM_in_fsv3041, (double)message.value, source, dest);
                target->set_fsv3041(source, message.value != 0);
                break;
            }
            case MessageNumber::ENUM_in_fsv3051:
            {
                LOG_MESSAGE(ENUM_in_fsv3051, (double)message.value, source, dest);
                target->set_fsv3051(source, message.value != 0);
                break;
            }
            case MessageNumber::ENUM_in_fsv4023:
            {
                LOG_MESSAGE(ENUM_in_fsv4023, (double)message.value, source, dest);
                target->set_fsv4023(source, message.value != 0);
                break;
            }
            case MessageNumber::ENUM_in_fsv4061:
            {
                LOG_MESSAGE(ENUM_in_fsv4061, (double)message.value, source, dest);
                target->set_fsv4061(source, message.value != 0);
                break;
            }
            case MessageNumber::ENUM_in_fsv5022:
            {
                LOG_MESSAGE(ENUM_in_fsv5022, (double)message.value, source, dest);
                target->set_fsv5022(source, message.value != 0);
                break;
            }
            case MessageNumber::ENUM_in_fsv5041:
            {
                LOG_MESSAGE(ENUM_in_fsv5041, (double)message.value, source, dest);
                target->set_fsv5041(source, message.value != 0);
                break;
            }
            case MessageNumber::ENUM_in_fsv5043:
            {
                LOG_MESSAGE(ENUM_in_fsv5043, (double)message.value, source, dest);
                target->set_fsv5043(source, message.value != 0);
                break;
            }
            case MessageNumber::ENUM_in_fsv5051:
            {
                LOG_MESSAGE(ENUM_in_fsv5051, (double)message.value, source, dest);
                target->set_fsv5051(source, message.value != 0);
                break;
            }
            case MessageNumber::ENUM_in_fsv5081:
            {
                LOG_MESSAGE(ENUM_in_fsv5081, (double)message.value, source, dest);
                target->set_fsv5081(source, message.value != 0);
                break;
            }
            case MessageNumber::ENUM_in_fsv5091:
            {
                LOG_MESSAGE(ENUM_in_fsv5091, (double)message.value, source, dest);
                target->set_fsv5091(source, message.value != 0);
                break;
            }
            case MessageNumber::ENUM_in_fsv5094:
            {
                LOG_MESSAGE(ENUM_in_fsv5094, (double)message.value, source, dest);
                target->set_fsv5094(source, message.value != 0);
                break;
            }
            case MessageNumber::ENUM_in_operation_automatic_cleaning:
            {
                LOG_MESSAGE(ENUM_in_operation_automatic_cleaning, (double)message.value, source, dest);
                target->set_automatic_cleaning(source, message.value != 0);
                break;
            }
            case MessageNumber::ENUM_in_water_heater_power:
            {
                LOG_MESSAGE(ENUM_in_water_heater_power, (double)message.value, source, dest);
                target->set_water_heater_power(source, message.value != 0);
                break;
            }
            case MessageNumber::ENUM_in_operation_mode:
            {
                LOG_MESSAGE(ENUM_in_operation_mode, (double)message.value, source, dest);
                target->set_mode(source, operation_mode_to_mode(message.value));
                break;
            }
            case MessageNumber::ENUM_in_water_heater_mode:
            {
                LOG_MESSAGE(ENUM_in_water_heater_mode, (double)message.value, source, dest);
                target->set_water_heater_mode(source, water_heater_mode_to_waterheatermode(message.value));
                return;
            }
            case MessageNumber::ENUM_in_fan_mode:
            {
                LOG_MESSAGE(ENUM_in_fan_mode, (double)message.value, source, dest);
                FanMode mode = FanMode::Unknown;
                if (message.value == 0)
                    mode = FanMode::Auto;
                else if (message.value == 1)
                    mode = FanMode::Low;
                else if (message.value == 2)
                    mode = FanMode::Mid;
                else if (message.value == 3)
                    mode = FanMode::High;
                else if (message.value == 4)
                    mode = FanMode::Turbo;
                target->set_fanmode(source, mode);
                break;
            }
            case MessageNumber::ENUM_in_fan_mode_real:
            {
                LOG_MESSAGE(ENUM_in_fan_mode_real, (double)message.value, source, dest);
                break;
            }
            case MessageNumber::ENUM_in_alt_mode:
            {
                LOG_MESSAGE(ENUM_in_alt_mode, (double)message.value, source, dest);
                target->set_altmode(source, message.value);
                break;
            }
            case MessageNumber::ENUM_in_louver_hl_swing:
            {
                LOG_MESSAGE(ENUM_in_louver_hl_swing, (double)message.value, source, dest);
                target->set_swing_vertical(source, message.value == 1);
                break;
            }
            case MessageNumber::ENUM_in_louver_lr_swing:
            {
                LOG_MESSAGE(ENUM_in_louver_lr_swing, (double)message.value, source, dest);
                target->set_swing_horizontal(source, message.value == 1);
                break;
            }
            case MessageNumber::VAR_in_temp_water_tank_f:
            {
                LOG_MESSAGE(VAR_in_temp_water_tank_f, (double)message.value, source, dest);
                break;
            }
            case MessageNumber::VAR_out_sensor_airout:
            {
                double temp = (double)((int16_t)message.value) / (double)10;
                LOG_MESSAGE(VAR_out_sensor_airout, temp, source, dest);
                target->set_outdoor_temperature(source, temp);
                break;
            }
            case MessageNumber::VAR_in_temp_eva_in_f:
            {
                double temp = ((int16_t)message.value) / 10.0;
                LOG_MESSAGE(VAR_in_temp_eva_in_f, temp, source, dest);
                target->set_indoor_eva_in_temperature(source, temp);
                break;
            }
            case MessageNumber::VAR_in_temp_eva_out_f:
            {
                double temp = ((int16_t)message.value) / 10.0;
                LOG_MESSAGE(VAR_in_temp_eva_out_f, temp, source, dest);
                target->set_indoor_eva_out_temperature(source, temp);
                break;
            }
            case MessageNumber::VAR_out_sensor_condout:
            {
                double temp = ((int16_t)message.value) / 10.0;
                LOG_MESSAGE(VAR_out_sensor_condout, temp, source, dest);
                target->set_outdoor_condout_temperature(source, temp);
                break;
            }
            case MessageNumber::VAR_out_sensor_suction:
            {
                double temp = ((int16_t)message.value) / 10.0;
                LOG_MESSAGE(VAR_out_sensor_suction, temp, source, dest);
                target->set_outdoor_suction_temperature(source, temp);
                break;
            }
            
            case MessageNumber::VAR_in_temp_water_in_f:
            {
                double temp = ((int16_t)message.value) / 10.0;
                LOG_MESSAGE(VAR_in_temp_water_in_f, temp, source, dest);
                target->set_flow_return_temperature(source, temp);
                break;
            }
            case MessageNumber::VAR_out_error_code:
            {
                int code = static_cast<int>(message.value);
                if (debug_log_messages)
                {
                    ESP_LOGW(TAG, "s:%s d:%s VAR_out_error_code %d", source.c_str(), dest.c_str(), code);
                }
                target->set_error_code(source, code);
                break;
            }
            case MessageNumber::VAR_out_ventilator:
            {
                int code = static_cast<int>(message.value);
                if (debug_log_messages)
                {
                    ESP_LOGW(TAG, "s:%s d:%s VAR_out_ventilator %d", source.c_str(), dest.c_str(), code);
                }
                target->set_ventilator(source, code);
                break;
            }
            case MessageNumber::VAR_in_waterpump_pwm:
            {
                int code = static_cast<int>(message.value);
                if (debug_log_messages)
                {
                    ESP_LOGW(TAG, "s:%s d:%s VAR_in_waterpump_pwm %d", source.c_str(), dest.c_str(), code);
                }
                target->set_waterpump_pwm(source, code);
                break;
            }
            case MessageNumber::VAR_out_compressor_frequency_ratio:
            {
                int code = static_cast<int>(message.value);
                if (debug_log_messages)
                {
                    ESP_LOGW(TAG, "s:%s d:%s VAR_out_compressor_frequency_ratio %d", source.c_str(), dest.c_str(), code);
                }
                target->set_compressor_frequency_ratio(source, code);
                break;
            }
            case MessageNumber::LVAR_OUT_CONTROL_WATTMETER_1W_1MIN_SUM:
            {
                double value = static_cast<double>(message.value);
                LOG_MESSAGE(LVAR_OUT_CONTROL_WATTMETER_1W_1MIN_SUM, value, source, dest);
                target->set_outdoor_instantaneous_power(source, value);
                break;
            }
            case MessageNumber::LVAR_OUT_CONTROL_WATTMETER_ALL_UNIT_ACCUM:
            {
                double value = static_cast<double>(message.value);
                LOG_MESSAGE(LVAR_OUT_CONTROL_WATTMETER_ALL_UNIT_ACCUM, value, source, dest);
                target->set_outdoor_cumulative_energy(source, value);
                break;
            }
            case MessageNumber::VAR_OUT_SENSOR_CT1:
            {
                double value = static_cast<double>(message.value);
                LOG_MESSAGE(VAR_OUT_SENSOR_CT1, value, source, dest);
                target->set_outdoor_current(source, value);
                break;
            }
            case MessageNumber::LVAR_NM_OUT_SENSOR_VOLTAGE:
            {
                double value = static_cast<double>(message.value);
                LOG_MESSAGE(LVAR_NM_OUT_SENSOR_VOLTAGE, value, source, dest);
                target->set_outdoor_voltage(source, value);
                break;
            }
            default:
            {
                double value = 0;
                switch ((uint16_t)message.messageNumber)
                {
                case 0x4260:
                    value = (double)message.value / 10.0;
                    LOG_MESSAGE(VAR_IN_FSV_3021, value, source, dest);
                    break;

                case 0x4261:
                    value = (double)message.value / 10.0;
                    LOG_MESSAGE(VAR_IN_FSV_3022, value, source, dest);
                    break;

                case 0x4262:
                    value = (double)message.value / 10.0;
                    LOG_MESSAGE(VAR_IN_FSV_3023, value, source, dest);
                    break;

                case 0x8411:
                    value = (double)message.value;
                    LOG_MESSAGE(NASA_OUTDOOR_CONTROL_WATTMETER_1UNIT, value, source, dest);
                    break;

                case 0x8427:
                    value = (double)message.value;
                    LOG_MESSAGE(total_produced_energy, value, source, dest);
                    break;

                case 0x8426:
                    value = (double)message.value;
                    LOG_MESSAGE(actual_produced_energy, value, source, dest);
                    break;

                case 0x8415:
                    value = (double)message.value;
                    LOG_MESSAGE(NASA_OUTDOOR_CONTROL_WATTMETER_TOTAL_SUM, value, source, dest);
                    break;

                case 0x8416:
                    value = (double)message.value;
                    LOG_MESSAGE(NASA_OUTDOOR_CONTROL_WATTMETER_TOTAL_SUM_ACCUM, value, source, dest);
                    break;

                default:
                    if (debug_log_undefined_messages)
                    {
                        ESP_LOGW(TAG, "Undefined s:%s d:%s %s", source.c_str(), dest.c_str(), message.to_string().c_str());
                    }
                    break;
                }
                break;
            }
            }
        }

        DecodeResult try_decode_nasa_packet(std::vector<uint8_t> data)
        {
            return packet_.decode(data);
        }

        void process_nasa_packet(MessageTarget *target)
        {
            const auto source = packet_.sa.to_string();
            const auto dest = packet_.da.to_string();

            target->register_address(source);

            if (debug_log_undefined_messages)
            {
                ESP_LOGW(TAG, "MSG: %s", packet_.to_string().c_str());
            }

            if (packet_.command.dataType == DataType::Ack)
            {
                bool ack_found = false;
                for (auto it = sent_packets.begin(); it != sent_packets.end(); ++it)
                {
                    if (it->packet.command.packetNumber == packet_.command.packetNumber)
                    {
                        ESP_LOGW(TAG, "found Ack for packet number %d", it->packet.command.packetNumber);
                                                                        
                        it = sent_packets.erase(it);
                        ack_found = true;
                        break;
                    }
                }

                if (!ack_found)
                {
                    ESP_LOGW(TAG, "Ack not found for packet number %d", packet_.command.packetNumber);
                }

                ESP_LOGW(TAG, "Ack %s sent_packets size: %d", packet_.to_string().c_str(), sent_packets.size());
                return;
            }

            if (packet_.command.dataType == DataType::Request)
            {
                ESP_LOGW(TAG, "Request %s", packet_.to_string().c_str());
                return;
            }
            if (packet_.command.dataType == DataType::Response)
            {
                ESP_LOGW(TAG, "Response %s", packet_.to_string().c_str());
                //return;  // No return to continue with process_messageset
                bool response_found = false;
                for (auto it = sent_packets.begin(); it != sent_packets.end(); ++it)
                {
                    if (it->packet.command.packetNumber == packet_.command.packetNumber)
                    {
                        ESP_LOGW(TAG, "found Response for packet number %d", it->packet.command.packetNumber);
                        sent_packets.erase(it);
                        response_found = true;
                        break;
                    }
                }
                for (auto &message : packet_.messages)
                {
                    process_messageset(source, dest, message, target);
                }
                return;
            }
            if (packet_.command.dataType == DataType::Write)
            {
                ESP_LOGW(TAG, "Write %s", packet_.to_string().c_str());
                return;
            }
            if (packet_.command.dataType == DataType::Nack)
            {
                ESP_LOGW(TAG, "Nack %s", packet_.to_string().c_str());
                return;
            }
            if (packet_.command.dataType == DataType::Read)
            {
                ESP_LOGW(TAG, "Read %s", packet_.to_string().c_str());
                return;
            }

            if (packet_.command.dataType != DataType::Notification)
                return;

            for (auto &message : packet_.messages)
            {
                process_messageset(source, dest, message, target);
            }

            uint32_t now = millis();
            auto it = sent_packets.begin();  // Iterator für die Liste

            while (it != sent_packets.end()) {
                if (now - it->last_sent_time > 1750 && it->retry_count < 3) {
                    it->retry_count++;
                    it->last_sent_time = now;
                    auto data = it->packet.encode();
                    target->publish_data(data);
                    ESP_LOGW(TAG, "Resending packet %d, attempt: %d", it->packet.command.packetNumber, it->retry_count);
                    ++it;  // Sicher weiter zum nächsten Element
                } 
                else if (it->retry_count >= 3) {
                    ESP_LOGW(TAG, "Packet %d failed after %d retries. Removing from list.", it->packet.command.packetNumber, it->retry_count);
                    it = sent_packets.erase(it);                     

                } 
                else {
                    ++it;  // Zum nächsten Element weitergehen
                }
            }
        }


        void process_messageset_debug(std::string source, std::string dest, MessageSet &message, MessageTarget *target)
        {
            if (source == "20.00.00" || source == "20.00.01" || source == "20.00.02" || source == "20.00.03")
                return;

            switch ((uint16_t)message.messageNumber)
            {
            case 0x4003:
                LOG_MESSAGE(ENUM_IN_OPERATION_VENT_POWER, message.value, source, dest);
                break;
            case 0x4004:
                LOG_MESSAGE(ENUM_IN_OPERATION_VENT_MODE, message.value, source, dest);
                break;
            case 0x4011:
                LOG_MESSAGE(ENUM_IN_LOUVER_HL_SWING, message.value, source, dest);
                break;
            case 0x4012:
                LOG_MESSAGE(ENUM_in_louver_hl_part_swing, message.value, source, dest);
                break;
            case 0x4060:
                LOG_MESSAGE(ENUM_IN_ALTERNATIVE_MODE, message.value, source, dest);
                break;
            case 0x406E:
                LOG_MESSAGE(ENUM_IN_QUIET_MODE, message.value, source, dest);
                break;
            case 0x4119:
                LOG_MESSAGE(ENUM_IN_OPERATION_POWER_ZONE1, message.value, source, dest);
                break;
            case 0x411E:
                LOG_MESSAGE(ENUM_IN_OPERATION_POWER_ZONE2, message.value, source, dest);
                break;
            case 0x4002: // ENUM_in_operation_mode_real
                // Todo Map
                LOG_MESSAGE(ENUM_in_operation_mode_real, message.value, source, dest);
                break;
            case 0x4008: // ENUM_in_fan_vent_mode
                LOG_MESSAGE(ENUM_in_fan_vent_mode, message.value, source, dest);
                // fan_vent_mode_to_fanmode();
                break;
            case 0x4211: // VAR_in_capacity_request unit = 'kW'
            {
                double temp = (double)message.value / (double)8.6;
                LOG_MESSAGE(VAR_in_capacity_request, temp, source, dest);
                break;
            }
            case 0x8001: // ENUM_out_operation_odu_mode
                // Todo Map
                LOG_MESSAGE(ENUM_out_operation_odu_mode, message.value, source, dest);
                break;

            case 0x8003: // ENUM_out_operation_heatcool
                //['Undefined', 'Cool', 'Heat', 'CoolMain', 'HeatMain'];
                // Todo Map
                LOG_MESSAGE(ENUM_out_operation_heatcool, message.value, source, dest);
                break;

            case 0x801a: // ENUM_out_load_4way
                LOG_MESSAGE(ENUM_out_load_4way, message.value, source, dest);
                break;

            case 0x8261: // VAR_OUT_SENSOR_PIPEIN3 unit = 'Celsius'
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_OUT_SENSOR_PIPEIN3, temp, source, dest);
                break;
            }
            case 0x8262: // VAR_OUT_SENSOR_PIPEIN4 unit = 'Celsius'
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_OUT_SENSOR_PIPEIN4, temp, source, dest);
                break;
            }
            case 0x8263: // VAR_OUT_SENSOR_PIPEIN5 unit = 'Celsius'
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_OUT_SENSOR_PIPEIN5, temp, source, dest);
                break;
            }
            case 0x8264: // VAR_OUT_SENSOR_PIPEOUT1 unit = 'Celsius'
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_OUT_SENSOR_PIPEOUT1, temp, source, dest);
                break;
            }
            case 0x8265: // VAR_OUT_SENSOR_PIPEOUT2 unit = 'Celsius'
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_OUT_SENSOR_PIPEOUT2, temp, source, dest);
                break;
            }
            case 0x8266: // VAR_OUT_SENSOR_PIPEOUT3 unit = 'Celsius'
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_OUT_SENSOR_PIPEOUT3, temp, source, dest);
                break;
            }
            case 0x8267: // VAR_OUT_SENSOR_PIPEOUT4 unit = 'Celsius'
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_OUT_SENSOR_PIPEOUT4, temp, source, dest);
                break;
            }
            case 0x8268: // VAR_OUT_SENSOR_PIPEOUT5 unit = 'Celsius'
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_OUT_SENSOR_PIPEOUT5, temp, source, dest);
                break;
            }
            case 0x8274: // VAR_out_control_order_cfreq_comp2
                LOG_MESSAGE(VAR_out_control_order_cfreq_comp2, message.value, source, dest);
                break;
            case 0x8275: // VAR_out_control_target_cfreq_comp2
                LOG_MESSAGE(VAR_out_control_target_cfreq_comp2, message.value, source, dest);
                break;

            case 0x82bc: // VAR_OUT_PROJECT_CODE
                LOG_MESSAGE(VAR_OUT_PROJECT_CODE, message.value, source, dest);
                break;

            case 0x82e3: // VAR_OUT_PRODUCT_OPTION_CAPA
                LOG_MESSAGE(VAR_OUT_PRODUCT_OPTION_CAPA, message.value, source, dest);
                break;

            case 0x8280: // VAR_out_sensor_top1 unit = 'Celsius'
            {
                double temp = (double)message.value / (double)10;
                LOG_MESSAGE(VAR_out_sensor_top1, temp, source, dest);
                break;
            }
            case 0x82db: // VAR_OUT_PHASE_CURRENT
                LOG_MESSAGE(VAR_OUT_PHASE_CURRENT, message.value, source, dest);
                break;

            case 0x402:
            case 0x409:
            case 0x40a:
            case 0x40b:
            case 0x40c:
            case 0x40d:
            case 0x40e:
            case 0x410:
            case 0x411:
            case 0x412:
            case 0x413:
            case 0x414:
            case 0x415:
            case 0x416:
            case 0x601:
            case 0x207:
            case 0x41b:
            case 0x60c:
            case 0x24fb:
            case 0x4015:
            case 0x4016:
            case 0x401b:
            case 0x4023:
            case 0x4024:
            case 0x4027:
            case 0x4028:
            case 0x402d:
            case 0x402e:
            case 0x4035:
            case 0x403e:
            case 0x403f:
            case 0x4043:
            case 0x4045:
            case 0x4046:
            case 0x4047:
            case 0x4048:
            case 0x4059:
            case 0x4074:
            case 0x407d:
            case 0x407e:
            case 0x40ae:
            case 0x40af:
            case 0x40bc:
            case 0x40bd:
            case 0x40d5:
            case 0x410a:
            case 0x410b:
            case 0x410c:
            case 0x4111:
            case 0x4112:
            case 0x42df:
            case 0x4604:
            case 0x80af:
            case 0x8204:
            case 0x820a:
            case 0x8218:
            case 0x821a:
            case 0x8223:
            case 0x4212:
            case 0x4222:
            case 0x4229:
            case 0x42e0:
            case 0x8229:
            case 0x822a:
            case 0x822b:
            case 0x822c:
            case 0x8233:
            case 0x8236:
            case 0x8237:
            case 0x8238:
            case 0x8239:
            case 0x823b:
            case 0x823d:
            case 0x42e3:
            case 0x42e5:
            case 0x440e:
            case 0x440f:
            case 0x4418:
            case 0x441b:
            case 0x441f:
            case 0x4420:
            case 0x4423:
            case 0x4424:
            case 0x8000:
            case 0x8002:
            case 0x800d:
            case 0x8010:
            case 0x8020:
            case 0x8030:
            case 0x8032:
            case 0x8033:
            case 0x8043:
            case 0x8045:
            case 0x8046:
            case 0x8048:
            case 0x8061:
            case 0x8066:
            case 0x8077:
            case 0x807c:
            case 0x807d:
            case 0x807e:
            case 0x8081:
            case 0x808c:
            case 0x808e:
            case 0x808f:
            case 0x809d:
            case 0x8047:
            case 0x8200:
            case 0x8201:
            case 0x8202:
            case 0x822d:
            case 0x8287:
            case 0x82a1:
            case 0x82b5:
            case 0x82b6:
            case 0x8608:
            case 0x860c:
            case 0x860d:
            case 0x840a:
            case 0x8410:
            case 0x823e:
            case 0x8247:
            case 0x8249:
            case 0x824b:
            case 0x824c:
            case 0x824f:
            case 0x8254:
            case 0x825f:
            case 0x8260:
            case 0x2400:
            case 0x2401:
            case 0x8601: // STR_out_install_inverter_and_bootloader_info
            case 0x608:  // STR_ad_dbcode_micom_main
            case 0x603:  // STR_ad_option_cycle
            case 0x602:  // STR_ad_option_install_2
            case 0x600:  // STR_ad_option_basic
            case 0x202:  // VAR_ad_error_code1
            case 0x42d1: // VAR_IN_DUST_SENSOR_PM10_0_VALUE
                if (debug_log_messages)
                {
                    ESP_LOGW(TAG, "s:%s d:%s VAR_IN_DUST_SENSOR_PM10_0_VALUE %s %li", source.c_str(), dest.c_str(), long_to_hex((int)message.messageNumber).c_str(), message.value);
                }
                break;   // Ingore cause not important
            case 0x42d2: // VAR_IN_DUST_SENSOR_PM2_5_VALUE
                if (debug_log_messages)
                {
                    ESP_LOGW(TAG, "s:%s d:%s VAR_IN_DUST_SENSOR_PM2_5_VALUE %s %li", source.c_str(), dest.c_str(), long_to_hex((int)message.messageNumber).c_str(), message.value);
                }
                break;   // Ingore cause not important
            case 0x42d3: // VAR_IN_DUST_SENSOR_PM1_0_VALUE
                if (debug_log_messages)
                {
                    ESP_LOGW(TAG, "s:%s d:%s VAR_IN_DUST_SENSOR_PM1_0_VALUE %s %li", source.c_str(), dest.c_str(), long_to_hex((int)message.messageNumber).c_str(), message.value);
                }
                break; // Ingore cause not important

            case 0x23:
            case 0x61d:
            case 0x400a:
            case 0x400f:
            case 0x42e1:
            case 0x42e2:
            case 0x42e4:
            case 0x22f9:
            case 0x22fa:
            case 0x22fb:
            case 0x22fc:
            case 0x22fd:
            case 0x22fe:
            case 0x22ff:
            case 0x80a7:
            case 0x80a8:
            case 0x80a9:
            case 0x80aa:
            case 0x80ab:
            case 0x80b2:
            case 0x4285:
            case 0x429d:
            case 0x826a:
            case 0x22f7:
            case 0x82da:
            case 0x82d9:
            case 0x82ee:
            case 0x82ef:
            case 0x82e6:
            case 0x82e5:
            case 0x82dd:
            case 0x4202:
            case 0x82d4:
            case 0x421c:
            case 0x8031:
            case 0x805e:
            case 0x8243:
            case 0x803f:
            case 0x808d:
            case 0x8248:
            case 0x823f:
            case 0x4204:
            case 0x4006:
            {
                // ESP_LOGW(TAG, "s:%s d:%s NoMap %s %li", source.c_str(), dest.c_str(), long_to_hex((int)message.messageNumber).c_str(), message.value);
                break; // message types which have no mapping in xml
            }

            default:
                if (debug_log_undefined_messages)
                {
                    ESP_LOGW(TAG, "s:%s d:%s !! unknown %s", source.c_str(), dest.c_str(), message.to_string().c_str());
                }
                break;
            }
        }

        void NasaProtocol::protocol_update(MessageTarget *target)
        {
            // Unused for NASA protocol
        }

    } // namespace samsung_ac
} // namespace esphome
