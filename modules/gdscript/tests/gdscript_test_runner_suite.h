/**************************************************************************/
/*  gdscript_test_runner_suite.h                                          */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#pragma once

#include "../gdscript_cache.h"
#include "../gdscript_parser.h"
#include "gdscript_test_runner.h"

#include "core/io/file_access.h"
#include "core/io/file_access_pack.h"
#include "core/io/pck_packer.h"
#include "core/io/resource_loader.h"
#include "tests/test_macros.h"
#include "tests/test_utils.h"

#ifdef TOOLS_ENABLED
#include "core/os/os.h"
#endif

namespace GDScriptTests {

class TestGDScriptCacheAccessor {
public:
	static bool has_shallow(String p_path) {
		return GDScriptCache::singleton->shallow_gdscript_cache.has(p_path);
	}

	static bool has_full(String p_path) {
		return GDScriptCache::singleton->full_gdscript_cache.has(p_path);
	}

	static bool has_retained_parser(String p_path) {
		return GDScriptCache::singleton->retained_parsers.has(p_path);
	}
};

inline void write_script(const String &p_path, const String &p_source) {
	Ref<FileAccess> file = FileAccess::open(p_path, FileAccess::WRITE);
	REQUIRE(file.is_valid());
	file->store_string(p_source);
}

inline const GDScriptParser::FunctionNode *find_function(const Ref<GDScriptParserRef> &p_parser_ref, const StringName &p_name) {
	const GDScriptParser::ClassNode *tree = p_parser_ref->get_parser()->get_tree();
	return tree->has_function(p_name) ? tree->get_member(p_name).function : nullptr;
}

// TODO: Handle some cases failing on release builds. See: https://github.com/godotengine/godot/pull/88452
#ifdef TOOLS_ENABLED
TEST_SUITE("[Modules][GDScript]") {
	TEST_CASE("Script compilation and runtime") {
		bool print_filenames = OS::get_singleton()->get_cmdline_args().find("--print-filenames") != nullptr;
		bool use_binary_tokens = OS::get_singleton()->get_cmdline_args().find("--use-binary-tokens") != nullptr;
		GDScriptTestRunner runner("modules/gdscript/tests/scripts", print_filenames, use_binary_tokens);
		int fail_count = runner.run_tests();
		INFO("Make sure `*.out` files have expected results.");
		REQUIRE_MESSAGE(fail_count == 0, "All GDScript tests should pass.");
	}
}
#endif // TOOLS_ENABLED

TEST_CASE("[Modules][GDScript] Load source code dynamically and run it") {
	GDScriptLanguage::get_singleton()->init();
	Ref<GDScript> gdscript = memnew(GDScript);
	gdscript->set_source_code(R"(
extends RefCounted

func _init():
	set_meta("result", 42)
)");
	// A spurious `Condition "err" is true` message is printed (despite parsing being successful and returning `OK`).
	// Silence it.
	ERR_PRINT_OFF;
	const Error error = gdscript->reload();
	ERR_PRINT_ON;
	CHECK_MESSAGE(error == OK, "The script should parse successfully.");

	// Run the script by assigning it to a reference-counted object.
	Ref<RefCounted> ref_counted = memnew(RefCounted);
	ref_counted->set_script(gdscript);
	CHECK_MESSAGE(int(ref_counted->get_meta("result")) == 42, "The script should assign object metadata successfully.");
}

TEST_CASE("[Modules][GDScript] Loading keeps ResourceCache and GDScriptCache in sync") {
	GDScriptLanguage::get_singleton()->init();
	const String path = TestUtils::get_temp_path("gdscript_load_test.gd");

	{
		Ref<FileAccess> fa = FileAccess::open(path, FileAccess::ModeFlags::WRITE);
		fa->store_string("extends Node\n");
		fa->close();
	}

	CHECK(!ResourceCache::has(path));
	CHECK(!TestGDScriptCacheAccessor::has_shallow(path));
	CHECK(!TestGDScriptCacheAccessor::has_full(path));

	Ref<GDScript> loaded = ResourceLoader::load(path);

	CHECK(ResourceCache::has(path));
	CHECK(!TestGDScriptCacheAccessor::has_shallow(path));
	CHECK(TestGDScriptCacheAccessor::has_full(path));
}

TEST_CASE("[Modules][GDScript] A running game keeps only the members of the scripts others depend on") {
	GDScriptLanguage::get_singleton()->init();
	const String base_path = TestUtils::get_temp_path("gdscript_cache_base.gd");
	const String child_path = TestUtils::get_temp_path("gdscript_cache_child.gd");

	// The annotation at the end of `trailing` belongs to the function after it, and has to outlive the body it stands in.
	write_script(base_path, R"(extends RefCounted
var doubled: int:
	get:
		var twice := 21 * 2
		return twice
var pick := func(a: int) -> int: return a + 1
func answer(offset := 1) -> int:
	var total := 40
	for i in 1:
		total += offset
	return total
func trailing():
	pass
	@warning_ignore("unused_parameter")
func after(unused):
	return "after"
)");
	write_script(child_path, vformat(R"(extends "%s"
func run() -> Array:
	return [answer(2), super.answer(), doubled, pick.call(4), after(0)]
)",
									 base_path));

	Error err = OK;
	Ref<GDScript> child = ResourceLoader::load(child_path, "", ResourceFormatLoader::CACHE_MODE_REUSE, &err);
	REQUIRE(err == OK);
	REQUIRE(child.is_valid());

	{
		Ref<RefCounted> instance = memnew(RefCounted);
		instance->set_script(child);
		const Array result = instance->call("run");
		CHECK(result == Array({ 42, 41, 42, 5, "after" }));
	}

	CHECK(TestGDScriptCacheAccessor::has_retained_parser(base_path));
	{
		Ref<GDScriptParserRef> base_parser = GDScriptCache::get_parser(base_path, GDScriptParserRef::INTERFACE_SOLVED, err);
		REQUIRE(err == OK);
		const GDScriptParser::FunctionNode *answer = find_function(base_parser, "answer");
		REQUIRE(answer != nullptr);
		CHECK(answer->parameters.size() == 1);
		CHECK(answer->body->statements.is_empty());
		CHECK(answer->body->has_return);

		ERR_PRINT_OFF;
		GDScriptCache::get_parser(base_path, GDScriptParserRef::FULLY_SOLVED, err);
		ERR_PRINT_ON;
		CHECK_MESSAGE(err == ERR_UNAVAILABLE, "Asking for bodies that were not kept has to fail, not to find empty ones.");
	}

	// A pack mounted since may hold another version of any file, so everything not in use is read again.
	{
		const String lone_path = TestUtils::get_temp_path("gdscript_cache_lone.gd");
		write_script(lone_path, "extends RefCounted\nfunc before() -> int:\n\treturn 1\n");
		GDScriptCache::get_parser(lone_path, GDScriptParserRef::PARSED, err);
		REQUIRE(err == OK);
		CHECK(TestGDScriptCacheAccessor::has_retained_parser(lone_path));

		write_script(lone_path, "extends RefCounted\nfunc behind() -> int:\n\treturn 1\n");
		const String pack_path = TestUtils::get_temp_path("gdscript_cache.pck");
		Ref<PCKPacker> packer;
		packer.instantiate();
		REQUIRE(packer->pck_start(pack_path) == OK);
		REQUIRE(packer->add_file("res://gdscript_cache_unrelated.gd", lone_path) == OK);
		REQUIRE(packer->flush() == OK);
		REQUIRE(PackedData::get_singleton()->add_pack(pack_path, true, 0) == OK);

		Ref<GDScriptParserRef> lone_parser = GDScriptCache::get_parser(lone_path, GDScriptParserRef::PARSED, err);
		REQUIRE(err == OK);
		CHECK(find_function(lone_parser, "behind") != nullptr);
		CHECK(find_function(lone_parser, "before") == nullptr);
		PackedData::get_singleton()->remove_path("res://gdscript_cache_unrelated.gd");
	}

	// A script that is loaded again from a file that changed is parsed again.
	{
		GDScriptCache::get_parser(base_path, GDScriptParserRef::PARSED, err);
		REQUIRE(err == OK);
		CHECK(TestGDScriptCacheAccessor::has_retained_parser(base_path));

		write_script(base_path, "extends RefCounted\nfunc other() -> int:\n\treturn 7\n");
		ResourceLoader::load(base_path, "", ResourceFormatLoader::CACHE_MODE_IGNORE, &err); // The mode that reads the file again.
		CHECK(err == OK);
		Ref<GDScriptParserRef> base_parser = GDScriptCache::get_parser(base_path, GDScriptParserRef::PARSED, err);
		REQUIRE(err == OK);
		CHECK(find_function(base_parser, "other") != nullptr);
		CHECK(find_function(base_parser, "answer") == nullptr);
	}
}

TEST_CASE("[Modules][GDScript] Validate built-in API") {
	GDScriptLanguage *lang = GDScriptLanguage::get_singleton();

	// Validate methods.
	List<MethodInfo> builtin_methods;
	lang->get_public_functions(&builtin_methods);

	SUBCASE("[Modules][GDScript] Validate built-in methods") {
		for (const MethodInfo &mi : builtin_methods) {
			for (int64_t i = 0; i < mi.arguments.size(); ++i) {
				TEST_COND((mi.arguments[i].name.is_empty() || mi.arguments[i].name.begins_with("_unnamed_arg")),
						vformat("Unnamed argument in position %d of built-in method '%s'.", i, mi.name));
			}
		}
	}

	// Validate annotations.
	List<MethodInfo> builtin_annotations;
	lang->get_public_annotations(&builtin_annotations);

	SUBCASE("[Modules][GDScript] Validate built-in annotations") {
		for (const MethodInfo &ai : builtin_annotations) {
			for (int64_t i = 0; i < ai.arguments.size(); ++i) {
				TEST_COND((ai.arguments[i].name.is_empty() || ai.arguments[i].name.begins_with("_unnamed_arg")),
						vformat("Unnamed argument in position %d of built-in annotation '%s'.", i, ai.name));
			}
		}
	}
}

static void check_single_multiline_string_error(const String &p_string, int p_start_line, int p_start_column, int p_end_line, int p_end_column, const String &p_message) {
	const String source = String("var s = \"\"\"\n") + p_string + "\n\"\"\"\n";

	GDScriptParser parser;
	parser.parse(source, "", false);
	const List<GDScriptParser::ParserError> &errors = parser.get_errors();

	REQUIRE_MESSAGE(errors.size() == 1, vformat("Expected exactly one error, got %d.", errors.size()));

	const GDScriptParser::ParserError &error = errors.front()->get();

	CHECK(error.start_line == p_start_line);
	CHECK(error.start_column == p_start_column);
	CHECK(error.end_line == p_end_line);
	CHECK(error.end_column == p_end_column);
	CHECK(error.message == p_message);
}

// These can't be part of the regular parser tests because they cannot test the position information of errors.
TEST_CASE("[Modules][GDScript] Validate multi-line string error positions") {
	check_single_multiline_string_error(String::chr(0x200E), 2, 1, 2, 2, "Invisible text direction control character present in the string, escape it (\"\\u200e\") to avoid confusion.");
	check_single_multiline_string_error("\\Uzzzzzz", 2, 3, 2, 4, "Invalid hexadecimal digit in unicode escape sequence.");
	check_single_multiline_string_error("\\p", 2, 1, 2, 3, "Invalid escape in string.");
	check_single_multiline_string_error("abc\ndef\nghi\\p", 4, 4, 4, 6, "Invalid escape in string.");
	check_single_multiline_string_error("\\uD800\\uD800", 2, 11, 2, 13, "Invalid UTF-16 sequence in string, unpaired lead surrogate.");
	check_single_multiline_string_error("\\uDC00", 2, 5, 2, 7, "Invalid UTF-16 sequence in string, unpaired trail surrogate.");
	check_single_multiline_string_error("\\uD800\\u0041", 2, 5, 2, 7, "Invalid UTF-16 sequence in string, unpaired lead surrogate.");
	check_single_multiline_string_error("\\uD800\"abc", 2, 5, 2, 7, "Invalid UTF-16 sequence in string, unpaired lead surrogate");
	check_single_multiline_string_error("\\uD800x", 2, 5, 2, 7, "Invalid UTF-16 sequence in string, unpaired lead surrogate");
	check_single_multiline_string_error("\\uD800\\\n\\u0041", 2, 5, 2, 7, "Invalid UTF-16 sequence in string, unpaired lead surrogate.");
	check_single_multiline_string_error("\\uD800\\", 2, 5, 2, 7, "Invalid UTF-16 sequence in string, unpaired lead surrogate");
	check_single_multiline_string_error("\\uD800\\\nx", 2, 5, 2, 7, "Invalid UTF-16 sequence in string, unpaired lead surrogate");
}

} // namespace GDScriptTests
