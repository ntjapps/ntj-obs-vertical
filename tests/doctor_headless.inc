// The NTJ Doctor in the real plugin. This file is included INSIDE main() of tests/headless_test.cpp (right before the
// step "a destination joins late ..."): it uses what main() has in scope (receiver, apply, set_dest, toggle, live_states,
// stop_and_wait, nothing_left, thread_count, wait_until, sleep_s, step, CHECK).
// The doctor's own code is tested in the project of ntj-obs-mcam; here only what this plugin gives it is checked.
{
	step("the NTJ Doctor: the section is valid idle and live, has no key, and the closed window costs nothing");
	// the menu entry comes last, so that the two entries of the plugin keep their places
	CHECK(fake_frontend_menu_count() == 3 && std::string(fake_frontend_menu_name(2)) == "NTJ Doctor", "menu has %d items",
	      fake_frontend_menu_count());
	auto doctor_json = [] {
		calldata_t cd;
		calldata_init(&cd);
		proc_handler_call(obs_get_proc_handler(), "ntj_doctor_section_vertical", &cd);
		const char *j = nullptr;
		calldata_get_string(&cd, "json", &j);
		std::string r = j ? j : "";
		calldata_free(&cd);
		return r;
	};
	{
		calldata_t cd;
		calldata_init(&cd);
		CHECK(proc_handler_call(obs_get_proc_handler(), "ntj_doctor_offer_vertical", &cd));
		long long version = 0;
		calldata_get_int(&cd, "version", &version);
		CHECK(version == ntj::doctor::kVersion, "offer %lld", version);
		calldata_free(&cd);
	}
	const char *secret = "SECRETKEY8f3a91c27d";
	auto r1 = receiver("doc1.mkv"), r2 = receiver("doc2.mkv");
	clear_dests();
	apply([&](obs_data_t *d) {
		obs_data_set_string(d, "size", "720x1280");
		obs_data_set_string(d, "encoder", "x264");
		obs_data_set_bool(d, "follow_obs", false);
	});
	set_dest(1, true, r1->url(), secret);
	set_dest(2, true, r2->url(), secret + 3); // a different key
	const int threads_before = thread_count();
	ntj::doctor::ParseResult idle_r = ntj::doctor::parse_section(doctor_json(), "vertical");
	CHECK(idle_r.ok, "refused: %s", idle_r.error.c_str());
	CHECK(idle_r.problems.empty(), "parts left out: %s", idle_r.problems.empty() ? "" : idle_r.problems[0].c_str());
	CHECK(thread_count() == threads_before, "reading the section started a thread: %d -> %d", threads_before, thread_count());
	{
		const ntj::doctor::Section &s = idle_r.section;
		CHECK(s.plugin == "vertical" && s.contract == ntj::doctor::kContract && !s.plugin_version.empty());
		CHECK(s.state == "Not sending. 2 destinations are switched on (2 vertical, 0 normal).", "state '%s'", s.state.c_str());
		int encoders = 0, composes = 0;
		bool x264 = false, inactive = true;
		for (const ntj::doctor::Workload &w : s.workloads) {
			inactive = inactive && !w.active;
			composes += w.kind == ntj::doctor::Kind::Compose;
			if (w.kind == ntj::doctor::Kind::Encode) {
				encoders += w.count;
				x264 = w.encoder == ntj::doctor::Encoder::X264 && w.width == 720 && w.height == 1280 && w.bitrate_kbps == 3500;
			}
		}
		CHECK(encoders == 1 && composes == 1 && x264 && inactive, "encoders %d composes %d x264 %d inactive %d", encoders, composes,
		      x264, inactive);
		CHECK(s.network_up_kbps && *s.network_up_kbps > 7000 && *s.network_up_kbps < 7400, "upload %.0f",
		      s.network_up_kbps ? *s.network_up_kbps : -1.0);
	}

	toggle();
	CHECK(live_states({1, 2}), "states '%s' '%s', status '%s'", dest_state(1).c_str(), dest_state(2).c_str(), status().c_str());
	{
		const std::string json = doctor_json();
		ntj::doctor::ParseResult r = ntj::doctor::parse_section(json, "vertical");
		CHECK(r.ok && r.problems.empty());
		CHECK(json.find(secret) == std::string::npos && json.find(secret + 3) == std::string::npos && json.find("127.0.0.1") == std::string::npos &&
			      json.find("rtmp") == std::string::npos,
		      "the section has a key or an address");
		CHECK(r.section.state.find("Live now: 'Test 1', 'Test 2' (2 of 2 switched on)") == 0, "state '%s'", r.section.state.c_str());
		bool all_active = !r.section.workloads.empty(), encoder_x264 = false;
		for (const ntj::doctor::Workload &w : r.section.workloads) {
			all_active = all_active && w.active;
			if (w.kind == ntj::doctor::Kind::Encode)
				encoder_x264 = w.encoder == ntj::doctor::Encoder::X264 && std::fabs(w.fps - 30) < 0.01;
		}
		CHECK(all_active && encoder_x264, "live workloads: active %d x264 at 30 %d", all_active, encoder_x264);
		CHECK(r.section.network_up_kbps && *r.section.network_up_kbps > 7000 && *r.section.network_up_kbps < 7400);
		CHECK(thread_count() <= threads_before + 16, "threads %d", thread_count()); // the session's own, no more
	}
	// a destination switched off while live: it no longer counts
	apply([&](obs_data_t *d) { obs_data_set_bool(d, "dest2_enabled", false); });
	CHECK(wait_until([] { return dest_state(2) == "Off" || dest_state(2) == "Stopped"; }, 15000), "state '%s'", dest_state(2).c_str());
	{
		ntj::doctor::ParseResult r = ntj::doctor::parse_section(doctor_json(), "vertical");
		CHECK(r.ok && r.section.network_up_kbps && *r.section.network_up_kbps > 3500 && *r.section.network_up_kbps < 3800,
		      "upload %.0f", r.section.network_up_kbps ? *r.section.network_up_kbps : -1.0);
	}
	stop_and_wait();
	nothing_left("after the doctor's stop");
	{
		ntj::doctor::ParseResult r = ntj::doctor::parse_section(doctor_json(), "vertical");
		bool any_active = false;
		for (const ntj::doctor::Workload &w : r.section.workloads)
			any_active = any_active || w.active;
		CHECK(r.ok && !any_active && r.section.state.find("Not sending.") == 0, "state '%s'", r.section.state.c_str());
	}
	r1->stop();
	r2->stop();
	clear_dests();
}

