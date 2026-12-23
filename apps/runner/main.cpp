// react2ap_runner <job.json>: renders the job and prints the result, or what is wrong, as JSON.
// Exit codes, the same as the CLI's: 0 done, 1 the graph or job cannot be used, 2 wrong usage, 3 internal error.
#include <exception>
#include <iostream>
#include <string>

#include "engine/json.h"
#include "platform/files.h"
#include "render.h"

using namespace react2ap;

namespace {

int report(const std::vector<GraphError>& errors, int exitCode) {
    std::string list;
    for (const auto& error : errors)
        list += (list.empty() ? "" : ",") + (R"({"code":)" + jsonString(error.code)) + R"(,"path":)" + jsonString(error.path) +
                R"(,"message":)" + jsonString(error.message) + "}";
    std::cout << R"({"errors":[)" << list << "]}\n";
    return exitCode;
}

int run(const std::filesystem::path& file) {
    std::vector<GraphError> errors;
    const auto job = readJob(file, errors);
    if (!job) return report(errors, 1);
    const auto result = render(*job, errors);
    if (!result) return report(errors, 1);
    if (!writeWav(job->output, *result)) return report({{"E_IO", "output", "Cannot write " + toUtf8(job->output)}}, 1);
    std::cout << R"({"sampleRate":)" << result->sampleRate << R"(,"channels":)" << result->channels.size()
              << R"(,"frames":)" << result->channels[0].size() << R"(,"latency":)" << result->latency
              << R"(,"tail":)" << (result->tail ? std::to_string(*result->tail) : "null")
              << R"(,"peakDb":)" << jsonNumber(result->peakDb) << R"(,"rmsDb":)" << jsonNumber(result->rmsDb)
              << R"(,"lufs":)" << jsonNumber(result->lufs) << "}\n";
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: react2ap_runner <job.json>\n";
        return 2;
    }
    try {
        return run(argv[1]);
    } catch (const std::exception& e) {
        return report({{"E_INTERNAL", "", e.what()}}, 3);
    }
}
