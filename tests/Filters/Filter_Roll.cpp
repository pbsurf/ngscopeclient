/***********************************************************************************************************************
*                                                                                                                      *
* ngscopeclient                                                                                                        *
*                                                                                                                      *
* Copyright (c) 2012-2026 Andrew D. Zonenberg and contributors                                                         *
* All rights reserved.                                                                                                 *
*                                                                                                                      *
* Redistribution and use in source and binary forms, with or without modification, are permitted provided that the     *
* following conditions are met:                                                                                        *
*                                                                                                                      *
*    * Redistributions of source code must retain the above copyright notice, this list of conditions, and the         *
*      following disclaimer.                                                                                           *
*                                                                                                                      *
*    * Redistributions in binary form must reproduce the above copyright notice, this list of conditions and the       *
*      following disclaimer in the documentation and/or other materials provided with the distribution.                *
*                                                                                                                      *
*    * Neither the name of the author nor the names of any contributors may be used to endorse or promote products     *
*      derived from this software without specific prior written permission.                                           *
*                                                                                                                      *
* THIS SOFTWARE IS PROVIDED BY THE AUTHORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED   *
* TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL *
* THE AUTHORS BE HELD LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES        *
* (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR       *
* BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT *
* (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE       *
* POSSIBILITY OF SUCH DAMAGE.                                                                                          *
*                                                                                                                      *
***********************************************************************************************************************/


/**
	@file
	@author ngscopeclient contributors
	@brief Unit tests for RollFilter
 */
#ifdef _CATCH2_V3
#include <catch2/catch_all.hpp>
#else
#include <catch2/catch.hpp>
#endif

#include "../../lib/scopehal/scopehal.h"
#include "../../lib/scopeprotocols/scopeprotocols.h"
#include "Filters.h"
#include "../../lib/scopehal/FilterGraphExecutor.h"

using namespace std;

///@brief 1 MS/s
static const int64_t ROLL_TEST_TIMESCALE = 1000000000LL;

///@brief Samples per test acquisition (1 ms at 1 MS/s)
static const size_t ROLL_TEST_DEPTH = 1000;

/**
	@brief Makes an acquisition of ROLL_TEST_DEPTH samples, all of the given value, starting t_us microseconds after
	100 s
 */
static UniformAnalogWaveform* MakeAcquisition(int64_t t_us, float value, int64_t timescale = ROLL_TEST_TIMESCALE)
{
	auto wfm = new UniformAnalogWaveform;
	wfm->m_timescale = timescale;
	wfm->m_triggerPhase = 0;
	wfm->m_startTimestamp = 100 + t_us / 1000000;
	wfm->m_startFemtoseconds = (t_us % 1000000) * 1000000000LL;
	wfm->Resize(ROLL_TEST_DEPTH);
	wfm->PrepareForCpuAccess();
	for(size_t i=0; i<ROLL_TEST_DEPTH; i++)
		wfm->m_samples[i] = value;
	wfm->MarkModifiedFromCpu();
	return wfm;
}

/**
	@brief Checks that output samples [first, first+count) are at times start, start+1... samples (plus phase fs), with
	the given value

	Times are where the samples are displayed: offset times timescale, plus the trigger phase.
 */
static void CheckRun(SparseAnalogWaveform* wfm, size_t first, size_t count, int64_t start, float value, int64_t phase = 0)
{
	REQUIRE(wfm->size() >= first + count);
	for(size_t i=0; i<count; i++)
	{
		int64_t t = wfm->m_offsets[first + i] * wfm->m_timescale + wfm->m_triggerPhase;
		REQUIRE(t == (start + static_cast<int64_t>(i)) * wfm->m_timescale + phase);
		REQUIRE(wfm->m_durations[first + i] == 1);
		REQUIRE(wfm->m_samples[first + i] == value);
	}
}

TEST_CASE("Filter_Roll")
{
	auto roll = Filter::CreateFilter("Roll", "#ffffff");
	REQUIRE(roll != nullptr);
	FilterReferencer rref(roll);

	auto chan = g_scope->GetOscilloscopeChannel(0);
	roll->SetInput("din", StreamDescriptor(chan, 0));

	FilterGraphExecutor exec;
	set<FlowGraphNode*> nodes;
	nodes.emplace(roll);

	//Feeds one acquisition through the filter and returns the output
	auto acquire = [&](UniformAnalogWaveform* acq)
	{
		chan->SetData(acq, 0);
		exec.RunBlocking(nodes);
		auto wfm = dynamic_cast<SparseAnalogWaveform*>(roll->GetData(0));
		REQUIRE(wfm != nullptr);
		wfm->PrepareForCpuAccess();
		return wfm;
	};

	SECTION("Timestamps")
	{
		//1 ms acquisitions 1.5 ms apart: 0.5 ms (500 sample) gaps. The newest is where it is on the input.
		acquire(MakeAcquisition(0, 1));
		acquire(MakeAcquisition(1500, 2));
		auto wfm = acquire(MakeAcquisition(3000, 3));

		REQUIRE(wfm->m_timescale == ROLL_TEST_TIMESCALE);
		REQUIRE(wfm->size() == 3 * ROLL_TEST_DEPTH);
		CheckRun(wfm, 0, ROLL_TEST_DEPTH, -3000, 1);
		CheckRun(wfm, ROLL_TEST_DEPTH, ROLL_TEST_DEPTH, -1500, 2);
		CheckRun(wfm, 2*ROLL_TEST_DEPTH, ROLL_TEST_DEPTH, 0, 3);
		REQUIRE(wfm->m_startTimestamp == 100);
		REQUIRE(wfm->m_startFemtoseconds == 3000LL * 1000000000LL);

		//Stored samples weren't moved: the trigger phase moved instead
		REQUIRE(wfm->m_offsets[0] == 0);
		REQUIRE(wfm->m_triggerPhase == -3000 * ROLL_TEST_TIMESCALE);

		//Refreshing again, or an older acquisition from the history, appends nothing
		exec.RunBlocking(nodes);
		wfm = acquire(MakeAcquisition(1500, 5));
		REQUIRE(wfm->size() == 3 * ROLL_TEST_DEPTH);
		CheckRun(wfm, 2*ROLL_TEST_DEPTH, ROLL_TEST_DEPTH, 0, 3);

		//Before the time span (3.8 ms back from the end of the newest), the oldest acquisition is dropped and the
		//next one cut. The oldest sample is more than the trim slack too old, so this trims now.
		roll->GetParameter("Time span").SetIntVal(3800LL * ROLL_TEST_TIMESCALE);
		wfm = acquire(MakeAcquisition(4500, 4));
		REQUIRE(wfm->size() == 800 + 2 * ROLL_TEST_DEPTH);
		CheckRun(wfm, 0, 800, -2800, 2);
		CheckRun(wfm, 800, ROLL_TEST_DEPTH, -1500, 3);
		CheckRun(wfm, 800 + ROLL_TEST_DEPTH, ROLL_TEST_DEPTH, 0, 4);

		//Trimming moved the newest acquisition to offset zero
		REQUIRE(wfm->m_offsets[800 + ROLL_TEST_DEPTH] == 0);
		REQUIRE(wfm->m_triggerPhase == 0);

		//Nothing left in the span: start again
		wfm = acquire(MakeAcquisition(20000, 6));
		REQUIRE(wfm->size() == ROLL_TEST_DEPTH);
		CheckRun(wfm, 0, ROLL_TEST_DEPTH, 0, 6);
	}

	SECTION("Batched trimming")
	{
		//2 ms span: trims once the oldest sample ends more than 2.5 ms before the end
		roll->GetParameter("Time span").SetIntVal(2000LL * ROLL_TEST_TIMESCALE);
		acquire(MakeAcquisition(0, 1));
		auto wfm = acquire(MakeAcquisition(1500, 2));
		REQUIRE(wfm->size() == 2 * ROLL_TEST_DEPTH);
		CheckRun(wfm, 0, ROLL_TEST_DEPTH, -1500, 1);

		wfm = acquire(MakeAcquisition(3000, 3));
		REQUIRE(wfm->size() == 500 + ROLL_TEST_DEPTH);
		CheckRun(wfm, 0, 500, -1000, 2);
		CheckRun(wfm, 500, ROLL_TEST_DEPTH, 0, 3);
	}

	SECTION("Sub-sample timestamps")
	{
		//Placed to the nearest sample, without drifting over many acquisitions 1001.2345 samples apart
		auto acq = MakeAcquisition(0, 1);
		acq->m_triggerPhase = 300000000LL;	//0.3 samples
		acquire(acq);
		SparseAnalogWaveform* wfm = nullptr;
		for(int i=1; i<=100; i++)
		{
			acq = MakeAcquisition(0, i);
			int64_t fs = static_cast<int64_t>(i) * (ROLL_TEST_DEPTH * ROLL_TEST_TIMESCALE + 1234500000LL);
			acq->m_startTimestamp = 100 + fs / 1000000000000000LL;
			acq->m_startFemtoseconds = fs % 1000000000000000LL;
			acq->m_triggerPhase = 300000000LL;
			wfm = acquire(acq);
		}

		//The newest is exactly where it is on the input, the first 100 * 1001.2345 samples before it, rounded
		CheckRun(wfm, wfm->size() - ROLL_TEST_DEPTH, ROLL_TEST_DEPTH, 0, 100, 300000000LL);
		CheckRun(wfm, 0, 1, -100123, 1, 300000000LL);
	}

	SECTION("Overlapping timestamps")
	{
		//Timestamps can't be that precise: an acquisition overlapping the last one is put right after it
		acquire(MakeAcquisition(0, 1));
		auto wfm = acquire(MakeAcquisition(600, 2));
		REQUIRE(wfm->size() == 2 * ROLL_TEST_DEPTH);
		CheckRun(wfm, 0, ROLL_TEST_DEPTH, -1000, 1);
		CheckRun(wfm, ROLL_TEST_DEPTH, ROLL_TEST_DEPTH, 0, 2);
	}

	SECTION("Back to back")
	{
		roll->GetParameter("Placement").ParseString("Back to back");
		acquire(MakeAcquisition(0, 1));
		acquire(MakeAcquisition(1500, 2));
		auto wfm = acquire(MakeAcquisition(900000, 3));
		REQUIRE(wfm->size() == 3 * ROLL_TEST_DEPTH);
		CheckRun(wfm, 0, ROLL_TEST_DEPTH, -2000, 1);
		CheckRun(wfm, ROLL_TEST_DEPTH, ROLL_TEST_DEPTH, -1000, 2);
		CheckRun(wfm, 2*ROLL_TEST_DEPTH, ROLL_TEST_DEPTH, 0, 3);
	}

	SECTION("Max samples")
	{
		//Over the maximum, trims to 80% of it
		roll->GetParameter("Max samples").SetIntVal(1500);
		acquire(MakeAcquisition(0, 1));
		auto wfm = acquire(MakeAcquisition(1000, 2));
		REQUIRE(wfm->size() == 1200);
		CheckRun(wfm, 0, 200, -200, 1);
		CheckRun(wfm, 200, ROLL_TEST_DEPTH, 0, 2);
	}

	SECTION("Sample rate change")
	{
		//Starts again, like a scope does when the timebase changes
		acquire(MakeAcquisition(0, 1));
		auto wfm = acquire(MakeAcquisition(1000, 2, 2 * ROLL_TEST_TIMESCALE));
		REQUIRE(wfm->m_timescale == 2 * ROLL_TEST_TIMESCALE);
		REQUIRE(wfm->size() == ROLL_TEST_DEPTH);
		CheckRun(wfm, 0, ROLL_TEST_DEPTH, 0, 2);
	}

	SECTION("Loaded from a session")
	{
		acquire(MakeAcquisition(0, 1));
		auto wfm = acquire(MakeAcquisition(1500, 2));

		//A new filter with a copy of the output, and the acquisition it was saved with on its input
		auto roll2 = Filter::CreateFilter("Roll", "#ffffff");
		FilterReferencer rref2(roll2);
		auto copy = new SparseAnalogWaveform;
		copy->m_timescale = wfm->m_timescale;
		copy->m_startTimestamp = wfm->m_startTimestamp;
		copy->m_startFemtoseconds = wfm->m_startFemtoseconds;
		copy->m_triggerPhase = wfm->m_triggerPhase;
		copy->Resize(wfm->size());
		copy->PrepareForCpuAccess();
		for(size_t i=0; i<wfm->size(); i++)
		{
			copy->m_offsets[i] = wfm->m_offsets[i];
			copy->m_durations[i] = wfm->m_durations[i];
			copy->m_samples[i] = wfm->m_samples[i];
		}
		copy->MarkModifiedFromCpu();
		roll2->SetData(copy, 0);
		roll2->SetInput("din", StreamDescriptor(chan, 0));

		set<FlowGraphNode*> nodes2;
		nodes2.emplace(roll2);

		//The saved acquisition isn't appended again
		exec.RunBlocking(nodes2);
		auto wfm2 = dynamic_cast<SparseAnalogWaveform*>(roll2->GetData(0));
		REQUIRE(wfm2 == copy);
		wfm2->PrepareForCpuAccess();
		REQUIRE(wfm2->size() == 2 * ROLL_TEST_DEPTH);

		//The next one is placed by its timestamp
		chan->SetData(MakeAcquisition(3000, 3), 0);
		exec.RunBlocking(nodes2);
		wfm2->PrepareForCpuAccess();
		REQUIRE(wfm2->size() == 3 * ROLL_TEST_DEPTH);
		CheckRun(wfm2, 0, ROLL_TEST_DEPTH, -3000, 1);
		CheckRun(wfm2, ROLL_TEST_DEPTH, ROLL_TEST_DEPTH, -1500, 2);
		CheckRun(wfm2, 2*ROLL_TEST_DEPTH, ROLL_TEST_DEPTH, 0, 3);

		roll2->SetInput("din", StreamDescriptor(nullptr, 0));
	}

	SECTION("Clear sweeps")
	{
		acquire(MakeAcquisition(0, 1));
		roll->ClearSweeps();
		REQUIRE(roll->GetData(0) == nullptr);

		//Starts again from the acquisition on the input
		exec.RunBlocking(nodes);
		auto wfm = dynamic_cast<SparseAnalogWaveform*>(roll->GetData(0));
		REQUIRE(wfm != nullptr);
		REQUIRE(wfm->size() == ROLL_TEST_DEPTH);
	}

	roll->SetInput("din", StreamDescriptor(nullptr, 0));
	chan->SetData(nullptr, 0);
}
