//===----------------------------------------------------------------------===//
//                         DuckDB
//
// decoder/delta_length_byte_array_decoder.hpp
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
class ReusableBuffer;
class Vector;

class DeltaLengthByteArrayDecoder {
public:
	explicit DeltaLengthByteArrayDecoder(ColumnReader &reader);

public:
	void InitializePage();

	void Read(BufferReader &block, const shared_ptr<ReusableBuffer> &owner, uint8_t *defines, idx_t read_count,
	          Vector &result, idx_t result_offset);
	void Skip(uint8_t *defines, idx_t skip_count);

private:
	template <bool HAS_DEFINES>
	void ReadInternal(BufferReader &block, const shared_ptr<ReusableBuffer> &owner, uint8_t *defines, idx_t read_count,
	                  Vector &result, idx_t result_offset);
	template <bool HAS_DEFINES>
	void SkipInternal(uint8_t *defines, idx_t skip_count);

private:
	ColumnReader &reader;
	ReusableBuffer &length_buffer;
	unsafe_array_ptr<const uint32_t> lengths {nullptr, 0};
	idx_t byte_array_count = 0;
	idx_t length_idx;
};

} // namespace duckdb
