#include <nanobind/nanobind.h>
#include <nanobind/stl/string_view.h>
#include <palmdoc/palmdoc_lz77.h>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace nb = nanobind;

class Buffer {
public:
    Buffer() = default;
    Buffer(const Buffer &) = delete;
    Buffer &operator=(const Buffer &) = delete;
    ~Buffer() {
        if (view.obj) PyBuffer_Release(&view);
    }

    Py_buffer view {};
    std::size_t size() const { return static_cast<std::size_t>(view.len); }
    const void *data() const { return view.buf; }
};

namespace nanobind::detail {

template <> struct type_caster<Buffer> {
    NB_TYPE_CASTER(Buffer, const_name("collections.abc.Buffer"))

    bool from_python(handle source, uint32_t, cleanup_list *) {
        if (!PyObject_CheckBuffer(source.ptr())) return false;
        Py_buffer view {};
        if (PyObject_GetBuffer(source.ptr(), &view, PyBUF_SIMPLE) != 0)
            nb::raise_python_error();
        value.view = view;
        return true;
    }
};

} // namespace nanobind::detail

namespace {

constexpr auto max_input_size = (std::numeric_limits<std::uint32_t>::max() / 2 - 16) / 2;

palmdoc::Compressor &compressor() {
    thread_local palmdoc::Compressor context;
    return context;
}

palmdoc::Level parse_level(const std::string_view level_name) {
    if (level_name == "fast") return palmdoc::Level::Fast;
    if (level_name == "balanced") return palmdoc::Level::Balanced;
    if (level_name == "best") return palmdoc::Level::Best;
    throw nb::value_error("level must be 'fast', 'balanced', or 'best'");
}

nb::bytes compress(const Buffer &data, const std::string_view level_name) {
    const auto level = parse_level(level_name);
    const auto size = data.size();
    if (size > max_input_size) {
        throw nb::value_error("Input exceeds the PalmDOC compression size limit");
    }
    if (size == 0) {
        return nb::bytes("", 0);
    }

    const palmdoc::Input input{static_cast<const palmdoc::Byte *>(data.data()), size};
    std::vector<palmdoc::Byte> output;
    palmdoc::Result result;
    {
        nb::gil_scoped_release release;
        output.resize(2 * size);
        result = palmdoc::compress(compressor(), input, output, level);
    }
    if (palmdoc::is_error(result)) {
        throw std::runtime_error("PalmDOC compression failed");
    }
    return nb::bytes(output.data(), result);
}

nb::list compress_blocks(const Buffer &data, const Py_ssize_t block_size,
                         const std::string_view level_name) {
    const auto level = parse_level(level_name);
    if (block_size <= 0) {
        throw nb::value_error("block_size must be positive");
    }
    const auto size = data.size();
    if (size == 0) {
        return nb::list();
    }
    const auto stride = std::min(static_cast<std::size_t>(block_size), size);
    if (stride > max_input_size) {
        throw nb::value_error("Block exceeds the PalmDOC compression size limit");
    }

    const auto count = 1 + (size - 1) / stride;
    const auto *input = static_cast<const palmdoc::Byte *>(data.data());
    std::unique_ptr<palmdoc::Byte[]> output;
    std::vector<std::size_t> lengths;
    {
        nb::gil_scoped_release release;
        output = std::make_unique_for_overwrite<palmdoc::Byte[]>(2 * size);
        lengths.resize(count);
        auto &context = compressor();
        for (std::size_t block = 0; block < count; ++block) {
            const auto offset = block * stride;
            const auto length = std::min(stride, size - offset);
            const auto result = palmdoc::compress(
                context, {input + offset, length}, {output.get() + 2 * offset, 2 * length}, level);
            if (palmdoc::is_error(result)) {
                throw std::runtime_error("PalmDOC compression failed");
            }
            lengths[block] = result;
        }
    }

    auto records = nb::steal<nb::list>(PyList_New(static_cast<Py_ssize_t>(count)));
    if (!records.is_valid()) nb::raise_python_error();
    for (std::size_t block = 0; block < count; ++block) {
        nb::bytes record(output.get() + 2 * (block * stride), lengths[block]);
        PyList_SET_ITEM(records.ptr(), static_cast<Py_ssize_t>(block), record.release().ptr());
    }
    return records;
}

nb::bytes decompress(const Buffer &data) {
    const auto size = data.size();
    if (size == 0) {
        return nb::bytes("", 0);
    }
    if (size > static_cast<std::size_t>(PY_SSIZE_T_MAX) / 5) {
        throw nb::value_error("Input exceeds the PalmDOC decompression size limit");
    }

    const palmdoc::Input input{static_cast<const palmdoc::Byte *>(data.data()), size};
    std::vector<palmdoc::Byte> output;
    palmdoc::Result result;
    {
        nb::gil_scoped_release release;
        output.resize(5 * size);
        result = palmdoc::decompress(input, output);
    }
    if (result == palmdoc::Error::InvalidInput) {
        throw nb::value_error("Malformed PalmDOC record");
    }
    if (palmdoc::is_error(result)) {
        throw std::runtime_error("PalmDOC decompression failed");
    }
    return nb::bytes(output.data(), result);
}

nb::bytes decompress_blocks(const Buffer &data, const nb::list &ranges) {
    const auto count = PyList_GET_SIZE(ranges.ptr());
    std::vector<std::pair<std::size_t, std::size_t>> spans;
    spans.reserve(count);
    std::size_t total = 0;
    for (Py_ssize_t i = 0; i < count; ++i) {
        auto *range = PyList_GET_ITEM(ranges.ptr(), i);
        if (!PyTuple_Check(range) || PyTuple_GET_SIZE(range) != 2) {
            throw nb::type_error("Each range must be a pair of integers");
        }
        auto *first = PyTuple_GET_ITEM(range, 0);
        auto *last = PyTuple_GET_ITEM(range, 1);
        if (!PyLong_Check(first) || !PyLong_Check(last)) {
            throw nb::type_error("Each range must be a pair of integers");
        }
        const auto start = PyLong_AsSize_t(first);
        if (PyErr_Occurred()) {
            PyErr_Clear();
            throw nb::value_error("Range endpoints must be within the input buffer");
        }
        const auto end = PyLong_AsSize_t(last);
        if (PyErr_Occurred() || start > end || end > data.size()) {
            PyErr_Clear();
            throw nb::value_error("Expected 0 <= start <= end <= input size");
        }
        const auto length = end - start;
        if (length > static_cast<std::size_t>(PY_SSIZE_T_MAX) / 5 - total) {
            throw nb::value_error("Input exceeds the PalmDOC decompression size limit");
        }
        spans.emplace_back(start, length);
        total += length;
    }
    if (!total) return nb::bytes("", 0);
    std::unique_ptr<palmdoc::Byte[]> output;
    std::size_t written = 0;
    {
        nb::gil_scoped_release release;
        output = std::make_unique_for_overwrite<palmdoc::Byte[]>(5 * total);
        const auto *input = static_cast<const palmdoc::Byte *>(data.data());
        for (const auto &[start, length] : spans) {
            if (!length) continue;
            const auto result = palmdoc::decompress(
                {input + start, length}, {output.get() + written, 5 * length});
            if (palmdoc::is_error(result)) throw nb::value_error("Malformed PalmDOC record");
            written += result;
        }
    }
    return nb::bytes(output.get(), written);
}

} // namespace

NB_MODULE(_core, module) {
    module.def("compress", &compress, nb::arg("data").noconvert(),
               nb::arg("level").noconvert() = "balanced");
    module.def("compress_blocks", &compress_blocks, nb::arg("data").noconvert(),
               nb::arg("block_size").noconvert() = 4096, nb::kw_only(),
               nb::arg("level").noconvert() = "balanced");
    module.def("decompress", &decompress, nb::arg("data").noconvert());
    module.def("decompress_blocks", &decompress_blocks, nb::arg("data").noconvert(),
               nb::arg("ranges").noconvert());
}
