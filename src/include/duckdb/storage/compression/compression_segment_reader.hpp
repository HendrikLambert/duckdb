//===----------------------------------------------------------------------===//
//                         DuckDB
//
// duckdb/storage/compression/compression_segment_reader.hpp
//
//
//===----------------------------------------------------------------------===//

#pragma once

#include "duckdb/common/buffer_reader.hpp"

namespace duckdb {

class BufferHandle;
class ColumnSegment;

using CompressionSegmentReader = BufferReader;

//! Returns a reader over the recorded segment bytes, or the remaining block bytes for legacy segments.
CompressionSegmentReader CreateCompressionSegmentReader(const BufferHandle &handle, const ColumnSegment &segment,
                                                        const char *context);

} // namespace duckdb
