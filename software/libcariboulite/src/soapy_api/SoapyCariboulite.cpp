#include <SoapySDR/Device.hpp>
#include <SoapySDR/Registry.hpp>
#include <algorithm>
#include <cctype>
#include <sstream>
#include "Cariboulite.hpp"


static system_type_en parseVariantArg(const SoapySDR::Kwargs &args)
{
    auto it = args.find("board_variant");
    if (it == args.end()) return system_type_unknown;
    std::string v = it->second;
    std::transform(v.begin(), v.end(), v.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    if (v == "full" || v == "6g" || v == "1") return system_type_cariboulite_full;
    if (v == "ism" || v == "2.4g" || v == "2") return system_type_cariboulite_ism;
    return system_type_unknown;
}

/***********************************************************************
 * Find available devices
 **********************************************************************/
SoapySDR::KwargsList findCariboulite(const SoapySDR::Kwargs &args)
{
    int count = 0;
    hat_board_info_st board_info;
    std::vector<SoapySDR::Kwargs> results;

    // Library Version
    cariboulite_lib_version_st lib_version;
    cariboulite_lib_version(&lib_version);

    SoapySDR_logf(SOAPY_SDR_DEBUG, "CaribouLite Lib v%d.%d rev %d",
                lib_version.major_version, lib_version.minor_version, lib_version.revision);

    // Detect CaribouLite board from device-tree HAT info
    count = hat_detect_board(&board_info);
    system_type_en forced = parseVariantArg(args);
    if (count <= 0)
    {
        if (forced == system_type_cariboulite_full || forced == system_type_cariboulite_ism)
        {
            memset(&board_info, 0, sizeof(board_info));
            snprintf(board_info.category_name, sizeof(board_info.category_name), "hat");
            snprintf(board_info.product_name, sizeof(board_info.product_name), "CaribouLite RPI Hat");
            snprintf(board_info.product_vendor, sizeof(board_info.product_vendor), "CaribouLabs LTD");
            snprintf(board_info.product_id, sizeof(board_info.product_id), "0x%04x", (unsigned)forced);
            snprintf(board_info.product_version, sizeof(board_info.product_version), "0x0001");
            snprintf(board_info.product_uuid, sizeof(board_info.product_uuid), "00000000-0000-0000-0000-000000000000");
            board_info.numeric_product_id = (uint32_t)forced;
            board_info.numeric_version = 1;
            board_info.numeric_serial_number = 1;
            count = 1;
        }
        else
        {
            SoapySDR_logf(SOAPY_SDR_DEBUG, "No Cariboulite boards found");
            return results;
        }
    }

    // to support for two channels, each CaribouLite detected will be identified as
    // two boards for the SoapyAPI
    int devId = 0;
    for (int i = 0; i < count; i++)
    {
        // make sure its our board
        if (!strcmp(board_info.product_name, "CaribouLite RPI Hat") &&
            (board_info.numeric_product_id == system_type_cariboulite_full ||
             board_info.numeric_product_id == system_type_cariboulite_ism))
        {
            for (int ch = 0; ch < 2; ch ++)
            {
                SoapySDR::Kwargs soapyInfo;

                // Construct serial numbers and labels
                std::stringstream serialstr;
                std::stringstream label;
                serialstr << std::hex << ((board_info.numeric_serial_number << 1) | ch);
                label << (ch?std::string("CaribouLite HiF"):std::string("CaribouLite S1G")) << "[" << serialstr.str() << "]";

                SoapySDR_logf(SOAPY_SDR_DEBUG, "Serial %s", serialstr.str().c_str());

                soapyInfo["device_id"] = std::to_string(devId);
                soapyInfo["label"] = label.str();
                soapyInfo["serial"] = serialstr.str();
                soapyInfo["name"] = board_info.product_name;
                soapyInfo["vendor"] = board_info.product_vendor;
                soapyInfo["uuid"] = board_info.product_uuid;
                soapyInfo["version"] = board_info.product_version;
                soapyInfo["channel"] = ch?"HiF":"S1G";
                if (forced != system_type_unknown)
                {
                    soapyInfo["board_variant"] = (forced == system_type_cariboulite_full) ? "full" : "ism";
                }
                devId++;

                results.push_back(soapyInfo);
            }
        }
    }

    // no filtering specified, return all results
    if (args.count("serial") == 0 &&
        args.count("label") == 0 &&
        args.count("device_id") == 0 &&
        args.count("channel") == 0) return results;

    // every key that was given has to match
    std::vector<SoapySDR::Kwargs> filteredResults;
    for (const SoapySDR::Kwargs &curArgs : results)
    {
        bool match = true;
        for (const char *key : {"serial", "label", "device_id", "channel"})
        {
            if (args.count(key) != 0 && args.at(key) != curArgs.at(key)) match = false;
        }
        if (match) filteredResults.push_back(curArgs);
    }

    return filteredResults;
}

/***********************************************************************
 * Make device instance
 **********************************************************************/
SoapySDR::Device *makeCariboulite(const SoapySDR::Kwargs &args)
{
    // the device search fills these in, so without them it found no matching board
    if (args.count("device_id") == 0 || args.count("label") == 0 || args.count("channel") == 0)
    {
        throw std::runtime_error( "No matching CaribouLite found. Check that the HAT is seated and that "
                                  "'SoapySDRUtil --find' lists it, and check any serial, label, device_id "
                                  "or channel you asked for" );
    }
    return new Cariboulite(args);
}

/***********************************************************************
 * Registration
 **********************************************************************/
static SoapySDR::Registry registerCariboulite("Cariboulite", &findCariboulite, &makeCariboulite, SOAPY_SDR_ABI_VERSION);
