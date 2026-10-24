#include "stok/core/benchmark.hpp"

#include "stok/core/perf_recorder.hpp"
#include "stok/core/profile.hpp"

#include <nlohmann/json.hpp>

#include <fstream>

namespace stok {

bool loadBenchmark(const std::filesystem::path &file, BenchmarkSpec *spec, std::string *error) {
    STOK_PROFILE_ZONE("loadBenchmark");
    auto fail = [&](const std::string &message) {
        if (error) {
            *error = message;
        }
        return false;
    };
    std::ifstream in(file);
    if (!in) {
        return fail("cannot open benchmark file " + file.string());
    }
    const nlohmann::json doc = nlohmann::json::parse(in, nullptr, false);
    if (!doc.is_object()) {
        return fail("benchmark file " + file.string() + " is not a JSON object");
    }
    BenchmarkSpec result;
    result.name = file.stem().string();
    result.description = doc.value("description", "");
    result.scene = doc.value("scene", "");
    if (const std::string script = doc.value("input_script", ""); !script.empty()) {
        result.inputScript = file.parent_path() / script;
    }
    result.frames = doc.value("frames", result.frames);
    result.warmup = doc.value("warmup", result.warmup);
    result.fixedDt = doc.value("fixed_dt", result.fixedDt);
    if (result.frames <= result.warmup || result.warmup < 0 || !(result.fixedDt > 0.0)) {
        return fail("benchmark " + result.name + ": needs frames > warmup >= 0 and fixed_dt > 0");
    }
    if (const auto it = doc.find("cvars"); it != doc.end() && it->is_object()) {
        for (const auto &[name, value] : it->items()) {
            result.cvars.emplace_back(name, value.is_string() ? value.get<std::string>() : value.dump());
        }
    }
    *spec = std::move(result);
    return true;
}

bool writeBenchmarkResult(const std::filesystem::path &file, const BenchmarkSpec &spec, const PerfRecorder &recorder,
                          const std::string &device, uint32_t width, uint32_t height, std::string *error) {
    STOK_PROFILE_ZONE("writeBenchmarkResult");
    const auto block = [](const PerfRecorder::Percentiles &p) {
        return nlohmann::json{{"p50", p.p50}, {"p95", p.p95}, {"p99", p.p99}, {"max", p.max}, {"avg", p.avg}};
    };
    nlohmann::json passes = nlohmann::json::object();
    for (const std::string &name : recorder.passNames()) {
        passes[name] = block(recorder.pass(name));
    }
    const nlohmann::json doc = {{"schemaVersion", 1},
                                {"benchmark", spec.name},
                                {"device", device},
                                {"frames", static_cast<int64_t>(recorder.size())},
                                {"warmup", spec.warmup},
                                {"width", width},
                                {"height", height},
                                {"cpuMs", block(recorder.cpu())},
                                {"gpuMs", block(recorder.gpu())},
                                {"passesMs", passes},
                                {"draws", recorder.averageDraws()},
                                {"triangles", recorder.averageTriangles()}};
    std::error_code ec;
    if (file.has_parent_path()) {
        std::filesystem::create_directories(file.parent_path(), ec);
    }
    std::ofstream out(file);
    if (!out) {
        if (error) {
            *error = "cannot write " + file.string();
        }
        return false;
    }
    out << doc.dump(2) << '\n';
    return true;
}

} // namespace stok
