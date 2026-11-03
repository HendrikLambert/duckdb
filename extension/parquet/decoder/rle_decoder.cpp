#include "decoder/rle_decoder.hpp"

#include <algorithm>
#include <stdexcept>

#include "column_reader.hpp"
#include "parquet_reader.hpp"
#include "reader/templated_column_reader.hpp"
#include "duckdb/common/assert.hpp"
#include "duckdb/common/helper.hpp"
#include "duckdb/common/shared_ptr_ipp.hpp"
#include "duckdb/common/types.hpp"
#include "duckdb/common/reusable_buffer.hpp"

namespace duckdb {
class Vector;

RLEDecoder::RLEDecoder(ColumnReader &reader) : reader(reader), decoded_data_buffer(reader.encoding_buffers[0]) {
}

void RLEDecoder::InitializePage() {
	if (reader.Type().id() != LogicalTypeId::BOOLEAN) {
		throw std::runtime_error("RLE encoding is only supported for boolean data");
	}
	auto &block = reader.block;
	block.Skip(sizeof(uint32_t));
	auto data = block.RemainingBytes();
	rle_decoder = make_uniq<RleBpDecoder>(data.data(), data.size(), 1);
}

void RLEDecoder::Read(uint8_t *defines, idx_t read_count, Vector &result, idx_t result_offset) {
	// RLE encoding for boolean
	D_ASSERT(reader.Type().id() == LogicalTypeId::BOOLEAN);
	idx_t valid_count = reader.GetValidCount(defines, read_count, result_offset);
	auto data = decoded_data_buffer.Allocate(reader.reader.allocator, sizeof(bool) * valid_count);
	rle_decoder->GetBatch<uint8_t>(data.data(), valid_count);
	BufferReader input(data, "Parquet decoded values");
	reader.PlainTemplated<bool, TemplatedParquetValueConversion<bool>>(input, defines, read_count, result_offset,
	                                                                   result);
}

void RLEDecoder::Skip(uint8_t *defines, idx_t skip_count) {
	idx_t valid_count = reader.GetValidCount(defines, skip_count);
	rle_decoder->Skip(valid_count);
}

} // namespace duckdb
