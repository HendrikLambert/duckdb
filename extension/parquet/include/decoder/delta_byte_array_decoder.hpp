//===----------------------------------------------------------------------===//
//                         DuckDB
//
// decoder/delta_byte_array_decoder.hpp
//
//
//===----------------------------------------------------------------------===//

#pragma once

#include <stdint.h>

#include "duckdb.hpp"
#include "parquet_dbp_decoder.hpp"
#include "duckdb/common/reusable_buffer.hpp"
#include "duckdb/common/shared_ptr_ipp.hpp"
#include "duckdb/common/typedefs.hpp"

namespace duckdb {
class ColumnReader;
class Allocator;
class ReusableBuffer;
class Vector;

class DeltaByteArrayDecoder {
public:
	explicit DeltaByteArrayDecoder(ColumnReader &reader);

public:
	void InitializePage();

	void Read(uint8_t *defines, idx_t read_count, Vector &result, idx_t result_offset);
	void Skip(uint8_t *defines, idx_t skip_count);

	static unsafe_array_ptr<const uint32_t> ReadDbpData(Allocator &allocator, BufferReader &buffer,
	                                                    ReusableBuffer &result_buffer);

private:
	ColumnReader &reader;

	//! Decoded data in plain Parquet page format
	shared_ptr<ReusableBuffer> plain_data;
	BufferReader plain_reader;
};

} // namespace duckdb
