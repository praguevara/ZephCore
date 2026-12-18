// ZTC: the contacts of ZephtaCore 1.19.0 ("<base>.N") under the names of ZephyrFsChunks, on the
// pinned LittleFS.
#include "test.h"
#include "host_fs.h"
#include "ContactChunks.h"
#include "ZephyrFsChunks.h"

#include <zephyr/fs/fs.h>

#include <cstring>
#include <string>
#include <vector>

namespace {

constexpr size_t REC = 152;
constexpr uint32_t PER_CHUNK = 26;
constexpr const char *BASE = "/lfs/contacts3";
using Ids = std::vector<uint32_t>;

Ids range(uint32_t from, uint32_t n)
{
	Ids v;
	for (uint32_t i = 0; i < n; i++) v.push_back(from + i);
	return v;
}

void record(uint32_t id, uint8_t *rec)
{
	for (size_t i = 0; i < REC; i++) rec[i] = (uint8_t)(id * 7 + i);
	std::memcpy(rec, &id, sizeof(id));
}

bool exists(const std::string &path)
{
	fs_dirent ent;
	return fs_stat(path.c_str(), &ent) == 0;
}

std::string oldChunk(uint32_t i) { return std::string(BASE) + "." + std::to_string(i); }

std::string newChunk(uint32_t i)
{
	char buf[48];
	CHECK(zephcore_chunks_path(buf, sizeof(buf), BASE, i));
	return buf;
}

void writeIds(const std::string &path, const Ids &ids)
{
	fs_file_t f;
	uint8_t rec[REC];
	fs_file_t_init(&f);
	CHECK(fs_open(&f, path.c_str(), FS_O_CREATE | FS_O_WRITE) == 0);
	for (uint32_t id : ids) {
		record(id, rec);
		CHECK(fs_write(&f, rec, REC) == (ssize_t)REC);
	}
	CHECK(fs_truncate(&f, (off_t)(ids.size() * REC)) == 0);
	CHECK(fs_close(&f) == 0);
}

/* As ZephtaCore 1.19.0 stored them. */
void writeOld(const Ids &ids)
{
	for (uint32_t i = 0; i * PER_CHUNK < ids.size(); i++) {
		auto from = ids.begin() + i * PER_CHUNK;
		writeIds(oldChunk(i), Ids(from, from + std::min<size_t>(PER_CHUNK, ids.end() - from)));
	}
}

Ids load()
{
	Ids got;
	zephcore_chunks_load(BASE, REC, [](void *ctx, const uint8_t *rec) {
		uint32_t id;
		std::memcpy(&id, rec, sizeof(id));
		static_cast<Ids *>(ctx)->push_back(id);
		return true;
	}, &got);
	return got;
}

bool save(const Ids &ids)
{
	uint32_t count;
	return zephcore_chunks_save(BASE, REC, [](void *ctx, uint32_t *pos, uint8_t *rec) {
		const Ids *l = static_cast<const Ids *>(ctx);
		if (*pos >= l->size()) return false;
		record((*l)[(*pos)++], rec);
		return true;
	}, const_cast<Ids *>(&ids), &count) && count == ids.size();
}

bool anyOld()
{
	for (uint32_t i = 0; i < 25; i++) if (exists(oldChunk(i))) return true;
	return false;
}

}  // namespace

TEST(cchunk_adopt, "ZTC-CCHUNK-001", "The .N chunks of 1.19.0 become .NNN with every contact in order, 510 on a 128 KB volume, and later saves work") {
	host_fs_format();
	Ids ids = range(1, 510);
	writeOld(ids);
	CHECK(contact_chunks_adopt(BASE));
	CHECK(!anyOld());
	host_fs_remount();
	CHECK(zephcore_chunks_migrate(BASE, REC));
	CHECK(load() == ids);
	ids[100] = 9000;
	CHECK(save(ids));
	CHECK(contact_chunks_adopt(BASE));
	CHECK(load() == ids);
}

TEST(cchunk_adopt_cut, "ZTC-CCHUNK-002", "A power cut at any step of the conversion loses no contact: the next boot finishes it") {
	const Ids ids = range(1, 300);
	host_fs_format();
	writeOld(ids);
	const std::vector<uint8_t> image(host_fs_image(), host_fs_image() + host_fs_image_size());
	long ops = host_fs_ops();
	CHECK(contact_chunks_adopt(BASE));
	const long total = host_fs_ops() - ops;
	CHECK(total > 0);
	for (long cut = 0; cut <= total; cut++) {
		std::memcpy(host_fs_image(), image.data(), image.size());
		host_fs_remount();
		host_fs_cut_after(cut);
		contact_chunks_adopt(BASE);
		host_fs_remount();
		CHECK(contact_chunks_adopt(BASE));
		CHECK(!anyOld());
		CHECK(load() == ids);
	}
}

TEST(cchunk_adopt_downgrade, "ZTC-CCHUNK-003", "Chunks written by a downgrade to 1.19.0 replace the older new ones, also after a power cut") {
	const Ids newer = range(1000, 40);
	host_fs_format();
	CHECK(save(range(1, 200)));
	writeOld(newer);
	const std::vector<uint8_t> image(host_fs_image(), host_fs_image() + host_fs_image_size());
	long ops = host_fs_ops();
	CHECK(contact_chunks_adopt(BASE));
	const long total = host_fs_ops() - ops;
	CHECK(load() == newer);
	for (long cut = 0; cut <= total; cut++) {
		std::memcpy(host_fs_image(), image.data(), image.size());
		host_fs_remount();
		host_fs_cut_after(cut);
		contact_chunks_adopt(BASE);
		host_fs_remount();
		CHECK(contact_chunks_adopt(BASE));
		CHECK(load() == newer);
	}
}

TEST(cchunk_single_file_wins, "ZTC-CCHUNK-004", "A single contacts3 file next to .N chunks is newer (1.19.0 removed it): it is the one migrated") {
	const Ids newer = range(1000, 60);
	host_fs_format();
	writeOld(range(1, 100));
	writeIds(BASE, newer);
	CHECK(contact_chunks_adopt(BASE));
	CHECK(!anyOld());
	CHECK(zephcore_chunks_migrate(BASE, REC));
	CHECK(load() == newer);
}

TEST(cchunk_nothing_to_adopt, "ZTC-CCHUNK-005", "Without .N chunks the conversion writes nothing and leaves the contacts alone") {
	host_fs_format();
	CHECK(contact_chunks_adopt(BASE));
	const Ids ids = range(1, 60);
	CHECK(save(ids));
	const long ops = host_fs_ops();
	CHECK(contact_chunks_adopt(BASE));
	CHECK(host_fs_ops() == ops);
	CHECK(load() == ids);
}

TEST(cchunk_count, "ZTC-CCHUNK-006", "The stored count is the one a complete load reads") {
	uint32_t n = 1;
	host_fs_format();
	CHECK(contact_chunks_count(BASE, REC, &n) && n == 0);
	CHECK(save(range(1, 60)));
	CHECK(contact_chunks_count(BASE, REC, &n) && n == 60);
	CHECK(load().size() == n);
}

TEST(cchunk_adopt_stale_tail, "ZTC-CCHUNK-007", "Chunks after the first one not full, left by a cut 1.19.0 save that it did not load, are removed, also after a power cut") {
	const Ids kept = range(1, PER_CHUNK + 10);
	host_fs_format();
	writeIds(oldChunk(0), range(1, PER_CHUNK));
	writeIds(oldChunk(1), range(PER_CHUNK + 1, 10));
	writeIds(oldChunk(2), range(500, PER_CHUNK));
	writeIds(oldChunk(3), range(600, 5));
	const std::vector<uint8_t> image(host_fs_image(), host_fs_image() + host_fs_image_size());
	long ops = host_fs_ops();
	CHECK(contact_chunks_adopt(BASE));
	const long total = host_fs_ops() - ops;
	CHECK(!anyOld());
	CHECK(load() == kept);
	for (long cut = 0; cut <= total; cut++) {
		std::memcpy(host_fs_image(), image.data(), image.size());
		host_fs_remount();
		host_fs_cut_after(cut);
		contact_chunks_adopt(BASE);
		host_fs_remount();
		CHECK(contact_chunks_adopt(BASE));
		CHECK(!anyOld());
		CHECK(load() == kept);
	}
}
