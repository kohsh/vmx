#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

namespace
{

bool runFile(const std::filesystem::path &path)
{
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in)
    {
        std::fprintf(stderr, "Failed to open corpus file: %s\n", path.string().c_str());
        return false;
    }
    const std::streamsize sz = in.tellg();
    if (sz < 0)
    {
        std::fprintf(stderr, "Failed to size corpus file: %s\n", path.string().c_str());
        return false;
    }
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    in.seekg(0, std::ios::beg);
    if (sz > 0 && !in.read(reinterpret_cast<char *>(buf.data()), sz))
    {
        std::fprintf(stderr, "Failed to read corpus file: %s\n", path.string().c_str());
        return false;
    }
    (void)LLVMFuzzerTestOneInput(buf.data(), buf.size());
    return true;
}

} // namespace

int main(int argc, char **argv)
{
    (void)LLVMFuzzerTestOneInput(nullptr, 0);

    std::vector<std::filesystem::path> files;
    for (int i = 1; i < argc; ++i)
    {
        const std::filesystem::path arg(argv[i]);
        std::error_code ec;
        if (std::filesystem::is_directory(arg, ec))
        {
            for (const auto &entry : std::filesystem::directory_iterator(arg, ec))
            {
                if (ec)
                {
                    std::fprintf(stderr, "Error reading corpus directory %s: %s\n",
                        arg.string().c_str(), ec.message().c_str());
                    return 1;
                }
                const auto name = entry.path().filename().string();
                if (!name.empty() && name[0] == '.')
                {
                    continue;
                }
                if (entry.is_regular_file(ec))
                {
                    files.push_back(entry.path());
                }
            }
        }
        else if (std::filesystem::is_regular_file(arg, ec))
        {
            files.push_back(arg);
        }
        else
        {
            std::fprintf(stderr, "Corpus path not found: %s\n", arg.string().c_str());
            return 1;
        }
    }

    std::sort(files.begin(), files.end());
    for (const auto &file : files)
    {
        if (!runFile(file))
        {
            return 1;
        }
    }
    return 0;
}
