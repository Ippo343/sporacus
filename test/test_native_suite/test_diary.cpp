#include <unity.h>

#include <cstring>
#include <string>
#include <vector>

#define TEST_SUITE_NAME "test_diary"
#include <memory>

#include "../support/fake-flash.h"
#include "../support/registry.h"
#include "diary.h"

namespace
{
constexpr uint32_t kUnix = 1800000000;

DiaryOp op(DiaryType type, const char* text, uint32_t grams = 0, uint32_t unixS = 0)
{
    DiaryOp o;
    o.type = type;
    std::strcpy(o.text, text);
    o.grams = grams;
    o.unixS = unixS;
    o.boot = 1;
    o.uptimeS = 10;
    return o;
}

struct DiaryRig
{
    FakeFlash flash{FlashLayout::kReports.end()};
    std::unique_ptr<Diary> diary;
    DiaryRig() { mount(); }
    void mount()
    {
        flash.powerOn();
        diary = std::make_unique<Diary>(flash);
        diary->mount();
    }
    const char* apply(const DiaryOp& o) { return diary->apply(o, 0); }
    std::string text(uint32_t i)
    {
        char out[kNoteSize];
        diary->readText(diary->at(i), out);
        return out;
    }
};

DiaryOp edit(uint16_t id, const char* text, uint32_t grams = 0, uint32_t unixS = 0)
{
    DiaryOp o = op(DiaryType::Note, text, grams, unixS);
    o.kind = DiaryOp::Kind::Edit;
    o.id = id;
    return o;
}
DiaryOp removal(uint16_t id)
{
    DiaryOp o;
    o.kind = DiaryOp::Kind::Remove;
    o.id = id;
    return o;
}

}  // namespace

TEST(test_diary_adds_edits_and_deletes_and_keeps_them)
{
    DiaryRig rig;
    TEST_ASSERT_NULL(rig.apply(op(DiaryType::Note, "first")));
    TEST_ASSERT_NULL(rig.apply(op(DiaryType::Picking, "", 100, kUnix)));
    TEST_ASSERT_NULL(rig.apply(op(DiaryType::Note, "third")));
    TEST_ASSERT_NULL(rig.apply(edit(1, "changed", 0, kUnix + 5)));
    TEST_ASSERT_EQUAL_STRING("that entry is of another kind", rig.apply(edit(2, "hi")));
    DiaryOp grams = edit(2, "", 150);
    grams.type = DiaryType::Picking;
    TEST_ASSERT_NULL(rig.apply(grams));
    TEST_ASSERT_NULL(rig.apply(removal(3)));
    TEST_ASSERT_EQUAL_STRING("no such entry", rig.apply(removal(3)));
    for (uint32_t pass = 0; pass < 2; ++pass, rig.mount())
    {
        TEST_ASSERT_EQUAL_UINT32(2, rig.diary->count());
        TEST_ASSERT_EQUAL_STRING("changed", rig.text(0).c_str());
        TEST_ASSERT_EQUAL_UINT32(kUnix + 5, rig.diary->at(0).unixS);
        TEST_ASSERT_EQUAL_UINT16(150, rig.diary->at(1).grams);
        TEST_ASSERT_EQUAL_UINT32(kUnix, rig.diary->at(1).unixS);
    }
    // Ids go on.
    TEST_ASSERT_NULL(rig.apply(op(DiaryType::Note, "more")));
    TEST_ASSERT_EQUAL_UINT16(4, rig.diary->at(2).id);
    TEST_ASSERT_TRUE(rig.diary->clear() || (rig.diary->prepare(), rig.diary->clear()));
    rig.mount();
    TEST_ASSERT_EQUAL_UINT32(0, rig.diary->count());
}

TEST(test_diary_refuses_bad_text_and_dates)
{
    DiaryRig rig;
    for (const char* bad : {"a\nb", "\xC3", "\xC0\xAF", "\xED\xA0\x80", "\xF4\x90\x80\x80", "\x80"})
        TEST_ASSERT_NOT_NULL(rig.apply(op(DiaryType::Note, bad)));
    TEST_ASSERT_NOT_NULL(rig.apply(op(DiaryType::Note, "")));
    TEST_ASSERT_NOT_NULL(rig.apply(op(DiaryType::Note, "x", 0, 5)));
    TEST_ASSERT_NOT_NULL(rig.apply(op(DiaryType::Picking, "", 0)));
    TEST_ASSERT_NOT_NULL(rig.apply(op(DiaryType::Picking, "", kMaxGrams + 1)));
    TEST_ASSERT_EQUAL_UINT32(0, rig.diary->count());
}

TEST(test_diary_dates_entries_once_the_clock_is_known)
{
    DiaryRig rig;
    TEST_ASSERT_NULL(rig.apply(op(DiaryType::Note, "undated")));
    TEST_ASSERT_EQUAL_UINT32(0, rig.diary->at(0).unixS);
    TEST_ASSERT_TRUE(rig.diary->clockKnown(1, kUnix));
    for (uint32_t pass = 0; pass < 2; ++pass, rig.mount())
        TEST_ASSERT_EQUAL_UINT32(kUnix + 10, rig.diary->at(0).unixS);
}

TEST(test_diary_suggests_a_new_flush_after_a_gap)
{
    DiaryRig rig;
    TEST_ASSERT_EQUAL_UINT8(1, rig.diary->suggestFlush(kUnix));
    TEST_ASSERT_NULL(rig.apply(op(DiaryType::Picking, "", 10, kUnix)));
    TEST_ASSERT_NULL(rig.apply(op(DiaryType::Picking, "", 10, kUnix + 5 * 86400)));
    TEST_ASSERT_EQUAL_UINT8(1, rig.diary->at(1).flush);
    TEST_ASSERT_NULL(rig.apply(op(DiaryType::Picking, "", 10, kUnix + 10 * 86400 + 1)));
    TEST_ASSERT_EQUAL_UINT8(2, rig.diary->at(2).flush);
    DiaryOp chosen = op(DiaryType::Picking, "", 10, kUnix + 30 * 86400);
    chosen.flush = 2;
    TEST_ASSERT_NULL(rig.apply(chosen));
    TEST_ASSERT_EQUAL_UINT8(2, rig.diary->at(3).flush);
}

TEST(test_diary_limits_what_is_live_and_refuses_before_the_area_is_full)
{
    DiaryRig rig;
    char long240[kNoteSize] = {};
    std::memset(long240, 'a', 240);
    uint32_t notes = 0;
    while (rig.apply(op(DiaryType::Note, long240)) == nullptr) ++notes;
    TEST_ASSERT_EQUAL_UINT32(kMaxNoteBytes / 240, notes);
    for (uint32_t i = 0; i < kMaxPickings; ++i)
        TEST_ASSERT_NULL(rig.apply(op(DiaryType::Picking, "", 1, kUnix)));
    TEST_ASSERT_NOT_NULL(rig.apply(op(DiaryType::Picking, "", 1)));
    // Edits are appended until the area says no, long after what a grow would write.
    uint32_t edits = 0;
    while (rig.apply(edit(1, long240)) == nullptr) ++edits;
    TEST_ASSERT_TRUE(edits > 100);
    TEST_ASSERT_EQUAL_STRING("diary area full: finish the grow", rig.apply(edit(1, long240)));
    // Deleting and the final note still work, and nothing is lost.
    TEST_ASSERT_NULL(rig.apply(removal(2)));
    TEST_ASSERT_NULL(rig.apply(op(DiaryType::FinalNote, long240)));
    const uint32_t count = rig.diary->count();
    rig.mount();
    TEST_ASSERT_EQUAL_UINT32(count, rig.diary->count());
    TEST_ASSERT_EQUAL_STRING(long240, rig.text(0).c_str());
}

// A cut at any byte of an add, an edit or a delete leaves the diary as before or after.
TEST(test_diary_survives_a_cut_anywhere_in_a_change)
{
    DiaryRig base;
    TEST_ASSERT_NULL(base.apply(op(DiaryType::Note, "one")));
    TEST_ASSERT_NULL(base.apply(op(DiaryType::Note, "two, rather longer than a slot")));
    const std::vector<uint8_t> before = base.flash.bytes;
    const DiaryOp changes[] = {op(DiaryType::Note, "a new one that spans a few slots of flash"),
                               edit(2, "another text"), removal(1)};
    for (const DiaryOp& change : changes)
    {
        for (uint32_t cut = 0;; ++cut)
        {
            DiaryRig rig;
            rig.flash.bytes = before;
            rig.mount();
            rig.flash.cutAfter(cut);
            const bool done = rig.apply(change) == nullptr;
            rig.mount();
            const uint32_t count = rig.diary->count();
            TEST_ASSERT_TRUE(count >= 1 && count <= 3);
            const bool removed = change.kind == DiaryOp::Kind::Remove;
            if (!removed) TEST_ASSERT_EQUAL_STRING("one", rig.text(0).c_str());
            // And it goes on working.
            TEST_ASSERT_NULL(rig.apply(op(DiaryType::Note, "after")));
            rig.mount();
            TEST_ASSERT_EQUAL_UINT32(count + 1, rig.diary->count());
            TEST_ASSERT_EQUAL_STRING("after", rig.text(count).c_str());
            if (done) break;
        }
    }
}
