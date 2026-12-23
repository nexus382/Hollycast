// SPDX-License-Identifier: GPL-2.0-or-later
#include "save_editor_cases.h"
#include <gtest/gtest.h>
TEST(VmuSaveEditor, AllocationAndProtection) {vmu_editor_test::allocation();}
TEST(VmuSaveEditor, ListsDamagedEntriesWithoutWriting) {vmu_editor_test::damaged();}
TEST(VmuSaveEditor, PackageFormatsAndArtwork) {vmu_editor_test::packages();}
TEST(VmuSaveEditor, TransactionSafety) {vmu_editor_test::transactions();}
TEST(VmuSaveEditor, PairPublicationSafety) {vmu_editor_test::pairedPublication();}
