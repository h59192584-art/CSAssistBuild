#include <openvino/openvino.hpp>
#include <openvino/core/preprocess/pre_post_process.hpp>
#include <filesystem>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>
#include <cwctype>
namespace fs = std::filesystem;

static std::wstring lower(std::wstring value) {
    for (auto& c : value) c = static_cast<wchar_t>(std::towlower(c));
    return value;
}
static bool floating(const ov::element::Type& t) {
    return t == ov::element::f32 || t == ov::element::f16;
}

// Conversion only: no capture, device output, GPU selection or inference.
int wmain(int argc, wchar_t** argv) {
    fs::path staging;
    try {
        if (argc != 5) {
            std::cerr << "Usage: OpenVinoIRConverter.exe input.onnx NEW_OUTPUT_DIRECTORY fp32|fp16 preserve|fp32|fp16\n";
            return 2;
        }
        const auto source = fs::absolute(fs::path(argv[1]));
        const auto dest = fs::absolute(fs::path(argv[2])).lexically_normal();
        const std::wstring weights = argv[3], output = argv[4];
        if (lower(source.extension().wstring()) != L".onnx" || !fs::is_regular_file(source))
            throw std::runtime_error("An existing ONNX file is required.");
        if (weights != L"fp32" && weights != L"fp16")
            throw std::runtime_error("Invalid weight compression mode.");
        if (output != L"preserve" && output != L"fp32" && output != L"fp16")
            throw std::runtime_error("Invalid output tensor mode.");
        if (fs::exists(dest) || !fs::is_directory(dest.parent_path()) || dest.filename().empty())
            throw std::runtime_error("Choose a new output directory in an existing parent directory.");

        ov::Core core;
        auto model = core.read_model(source);
        // Preserve the original model topology and I/O shapes. Only explicitly
        // requested output conversion is applied; no resize, NMS or class remapping.
        if (model->inputs().size() != 1 || model->outputs().size() != 1)
            throw std::runtime_error("This converter expects one input and one output.");
        const auto inputShape = model->input().get_partial_shape();
        const auto outputShape = model->output().get_partial_shape();
        const auto inputType = model->input().get_element_type();
        const auto originalOutput = model->output().get_element_type();
        if (!floating(inputType) || !floating(originalOutput))
            throw std::runtime_error("Only FP32/FP16 input and output tensors are supported.");
        const auto requestedOutput = output == L"preserve" ? originalOutput :
            (output == L"fp16" ? ov::element::f16 : ov::element::f32);
        if (requestedOutput != originalOutput) {
            ov::preprocess::PrePostProcessor ppp(model);
            ppp.output().tensor().set_element_type(requestedOutput);
            ppp.output().postprocess().convert_element_type(requestedOutput);
            model = ppp.build();
        }

        // Create a private sibling staging directory. Publish both files together
        // by renaming the directory only after successful read-back validation.
        for (int i = 0; i < 64; ++i) {
            auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
            auto candidate = dest.parent_path() / (L".ov_ir_tmp_" + std::to_wstring(nonce) + L"_" + std::to_wstring(i));
            std::error_code ec;
            if (fs::create_directory(candidate, ec)) { staging = candidate; break; }
            if (ec && ec != std::errc::file_exists) throw fs::filesystem_error("staging directory", candidate, ec);
        }
        if (staging.empty()) throw std::runtime_error("Unable to create staging directory.");
        const auto xml = staging / (source.stem().wstring() + L".xml");
        auto bin = xml;
        bin.replace_extension(L".bin");
        ov::save_model(model, xml, weights == L"fp16");
        if (!fs::is_regular_file(xml) || !fs::is_regular_file(bin) || fs::file_size(xml) == 0 || fs::file_size(bin) == 0)
            throw std::runtime_error("IR XML/BIN pair missing or empty.");
        {
            const auto loaded = core.read_model(xml);
            if (loaded->inputs().size() != 1 || loaded->outputs().size() != 1 ||
                loaded->input().get_partial_shape() != inputShape ||
                loaded->output().get_partial_shape() != outputShape ||
                loaded->input().get_element_type() != inputType ||
                loaded->output().get_element_type() != requestedOutput)
                throw std::runtime_error("Saved IR does not preserve the requested input/output contract.");
        }
        if (fs::exists(dest)) throw std::runtime_error("Output directory already exists; no overwrite.");
        fs::rename(staging, dest);
        staging.clear();
        std::cout << "IR conversion and reload validation succeeded. Output tensor: "
                  << requestedOutput.get_type_name() << "\n";
        return 0;
    } catch (const std::exception& e) {
        if (!staging.empty()) { std::error_code ec; fs::remove_all(staging, ec); }
        std::cerr << e.what() << "\n";
        return 1;
    }
}
