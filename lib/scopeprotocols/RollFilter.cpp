/***********************************************************************************************************************
*                                                                                                                      *
* libscopeprotocols                                                                                                    *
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
	@brief Implementation of RollFilter
 */

#include "../scopehal/scopehal.h"
#include "RollFilter.h"

using namespace std;

/**
	@brief Time from (s0, f0) to (s1, f1), in fs

	Femtosecond parts may be outside [0, 1 s). A double is precise to well under a sample at any sample rate over the
	time spans the filter keeps.
 */
static double TimeDiffFs(time_t s1, int64_t f1, time_t s0, int64_t f0)
{
	return static_cast<double>(s1 - s0) * FS_PER_SECOND + static_cast<double>(f1 - f0);
}

/**
	@brief Adds a number of fs to a time, keeping the fs part in [0, 1 s)
 */
static void AddFs(time_t& sec, int64_t& fs, int64_t delta)
{
	//(FS_PER_SECOND is a double, which isn't exact this far from zero)
	const int64_t fsPerSecond = 1000LL * 1000 * 1000 * 1000 * 1000;

	fs += delta;
	int64_t carry = fs / fsPerSecond;
	fs -= carry * fsPerSecond;
	if(fs < 0)
	{
		fs += fsPerSecond;
		carry --;
	}
	sec += carry;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Construction / destruction

RollFilter::RollFilter(const string& color)
	: Filter(color, CAT_MATH)
	, m_span(m_parameters["Time span"])
	, m_maxSamples(m_parameters["Max samples"])
	, m_placement(m_parameters["Placement"])
	, m_lastInputSec(0)
	, m_lastInputFs(0)
	, m_lastInputValid(false)
	, m_gridSec(0)
	, m_gridFs(0)
	, m_gridValid(false)
{
	AddStream(Unit(Unit::UNIT_VOLTS), "data", Stream::STREAM_TYPE_ANALOG, Stream::STREAM_HAS_GAPS);
	CreateInput<InputConstraintStreamType>("din", Stream::STREAM_TYPE_ANALOG);

	m_span = FilterParameter(FilterParameter::TYPE_INT, Unit(Unit::UNIT_FS));
	m_span.SetIntVal(10LL * 1000 * 1000 * 1000 * 1000 * 1000);

	m_maxSamples = FilterParameter(FilterParameter::TYPE_INT, Unit(Unit::UNIT_SAMPLEDEPTH));
	m_maxSamples.SetIntVal(10 * 1000 * 1000);

	m_placement = FilterParameter(FilterParameter::TYPE_ENUM, Unit(Unit::UNIT_COUNTS));
	m_placement.AddEnumValue("Timestamps", PLACE_TIMESTAMPS);
	m_placement.AddEnumValue("Back to back", PLACE_BACK_TO_BACK);
	m_placement.SetIntVal(PLACE_TIMESTAMPS);

	//Back to back placement moves offset zero away from the time it's at: work it out again
	m_placement.signal_changed().connect(sigc::mem_fun(*this, &RollFilter::OnPlacementChanged));
}

void RollFilter::OnPlacementChanged()
{
	m_gridValid = false;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Accessors

string RollFilter::GetProtocolName()
{
	return "Roll";
}

bool RollFilter::ShouldPersistWaveform()
{
	//Earlier acquisitions are gone from the input, so the output can't be regenerated
	return true;
}

void RollFilter::ClearSweeps()
{
	SetData(nullptr, 0);
	m_gridValid = false;

	//Start again from the acquisition on the input now
	m_lastInputValid = false;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Actual decoder logic

void RollFilter::Refresh(
	[[maybe_unused]] vk::raii::CommandBuffer& cmdBuf,
	[[maybe_unused]] shared_ptr<QueueHandle> queue)
{
	#ifdef HAVE_NVTX
		nvtx3::scoped_range nrange("RollFilter::Refresh");
	#endif

	ClearMessages();
	if(!VerifyAllInputsOK())
	{
		if(!GetInput(0))
			AddErrorMessage("Missing inputs", "No signal input connected");
		else if(!GetInputWaveform(0))
			AddErrorMessage("Missing inputs", "No waveform available at input");

		//Keep what we have: the input may come back
		return;
	}

	auto sin = GetInput(0);
	if(sin.GetXAxisUnits() != Unit(Unit::UNIT_FS))
	{
		AddErrorMessage("Invalid input", "Roll needs a time domain input");
		return;
	}
	m_xAxisUnit = Unit(Unit::UNIT_FS);

	//Start again if the input changed to a different unit
	auto yunit = sin.GetYAxisUnits();
	if( (GetData(0) != nullptr) && (m_streams[0].m_yAxisUnit != yunit) )
		ClearSweeps();
	SetYAxisUnits(yunit, 0);

	auto din = sin.GetData();
	if(!dynamic_cast<SparseAnalogWaveform*>(din) && !dynamic_cast<UniformAnalogWaveform*>(din))
	{
		AddErrorMessage("Invalid input", "Expected an analog waveform");
		return;
	}

	Append(din);
}

/**
	@brief Gets the time span, in ticks of the given timescale

	At most an hour, so times across the output (with the slack Trim() allows, and a pause before starting again) fit
	in an int64_t number of fs.
 */
double RollFilter::GetSpanTicks(int64_t timescale)
{
	double span = clamp(static_cast<double>(m_span.GetIntVal()), 1.0, MAX_SPAN_FS);
	return max(span / timescale, 1.0);
}

/**
	@brief Appends an acquisition to the output, if it's newer than the last one appended

	The filter is refreshed whenever the filter graph runs, not only when new data arrives, and browsing the history
	puts older acquisitions on the input: anything not newer than the last acquisition appended is skipped.

	Samples already stored are not moved: offset zero stays at a fixed time (m_gridSec, m_gridFs), and the trigger
	phase of the output puts the newest acquisition where it is on its input. Only Trim() moves samples, and only now
	and then.
 */
void RollFilter::Append(WaveformBase* din)
{
	size_t len = din->size();
	if(len == 0)
		return;

	auto sin = dynamic_cast<SparseAnalogWaveform*>(din);
	auto uin = dynamic_cast<UniformAnalogWaveform*>(din);
	int64_t ts = din->m_timescale;
	if(ts <= 0)
		return;

	//Start time of the acquisition, trigger phase included
	time_t inSec = din->m_startTimestamp;
	int64_t inFs = din->m_startFemtoseconds + din->m_triggerPhase;

	auto wfm = dynamic_cast<SparseAnalogWaveform*>(GetData(0));

	//Start again if the sample rate changed, like a scope does when the timebase changes
	if(wfm && (wfm->m_timescale != ts))
	{
		LogTrace("RollFilter: timescale changed from %" PRId64 " to %" PRId64 " fs, clearing\n",
			wfm->m_timescale, ts);
		SetData(nullptr, 0);
		wfm = nullptr;
		m_gridValid = false;
	}

	//Output loaded from a session (or placement changed): offset zero is at the time the output's timestamps and
	//trigger phase put it
	if(wfm && wfm->size() && (!m_lastInputValid || !m_gridValid))
	{
		wfm->PrepareForCpuAccess();
		time_t sec = wfm->m_startTimestamp;
		int64_t fs = wfm->m_startFemtoseconds;
		AddFs(sec, fs, wfm->m_triggerPhase);
		if(!m_gridValid)
		{
			m_gridSec = sec;
			m_gridFs = fs;
			m_gridValid = true;
		}

		//The acquisition the output was saved with isn't known exactly: anything starting before its last sample
		//can't be newer
		if(!m_lastInputValid)
		{
			AddFs(sec, fs, wfm->m_offsets[wfm->size() - 1] * ts);
			m_lastInputSec = sec;
			m_lastInputFs = fs;
			m_lastInputValid = true;
		}
	}

	if(m_lastInputValid && (TimeDiffFs(inSec, inFs, m_lastInputSec, m_lastInputFs) <= 0))
		return;
	m_lastInputSec = inSec;
	m_lastInputFs = inFs;
	m_lastInputValid = true;

	din->PrepareForCpuAccess();

	if(!wfm)
	{
		wfm = new SparseAnalogWaveform;
		wfm->m_timescale = ts;
		SetData(wfm, 0);

		//Same vertical scale as the input to begin with
		auto sdin = GetInput(0);
		SetVoltageRange(sdin.GetVoltageRange(), 0);
		SetOffset(sdin.GetOffset(), 0);
	}
	wfm->PrepareForCpuAccess();
	size_t oldLen = wfm->size();

	//Offset of the first input sample in the input's own ticks
	int64_t firstIn = sin ? sin->m_offsets[0] : 0;

	//Where the input's offset zero goes in the output
	int64_t base = 0;
	bool restart = (oldLen == 0) || !m_gridValid;
	if(!restart)
	{
		int64_t lastEnd = wfm->m_offsets[oldLen-1] + wfm->m_durations[oldLen-1];
		double pos = TimeDiffFs(inSec, inFs, m_gridSec, m_gridFs) / ts;

		if(m_placement.GetIntVal() == PLACE_BACK_TO_BACK)
			base = lastEnd - firstIn;

		//Long enough since the last acquisition that nothing we have is still in the span: start again
		else if( (pos + firstIn - lastEnd) > GetSpanTicks(ts))
			restart = true;

		else
		{
			//Overlapping the previous acquisition: the timestamps can't be that precise (they're often taken when
			//the data arrives, not at the trigger), so put it right after
			base = max<int64_t>(llround(pos), lastEnd - firstIn);
		}
	}
	if(restart)
	{
		oldLen = 0;
		wfm->clear();
		m_gridSec = inSec;
		m_gridFs = inFs;
		m_gridValid = true;
	}

	//Append the new samples
	wfm->Resize(oldLen + len);
	auto offs = wfm->m_offsets.GetCpuPointer();
	auto durs = wfm->m_durations.GetCpuPointer();
	auto samples = wfm->m_samples.GetCpuPointer();
	if(sin)
	{
		for(size_t i=0; i<len; i++)
		{
			offs[oldLen + i] = base + sin->m_offsets[i];
			durs[oldLen + i] = sin->m_durations[i];
			samples[oldLen + i] = sin->m_samples[i];
		}
	}
	else
	{
		for(size_t i=0; i<len; i++)
		{
			offs[oldLen + i] = base + static_cast<int64_t>(i);
			durs[oldLen + i] = 1;
			samples[oldLen + i] = uin->m_samples[i];
		}
	}

	//Timestamps of the newest acquisition, with the trigger phase putting it where it is on the input
	wfm->m_startTimestamp = din->m_startTimestamp;
	wfm->m_startFemtoseconds = din->m_startFemtoseconds;
	wfm->m_triggerPhase = din->m_triggerPhase - base * ts;

	Trim(wfm, base);

	wfm->m_revision ++;
	wfm->MarkModifiedFromCpu();
}

/**
	@brief Drops samples older than the time span, and the oldest beyond the maximum number of samples

	Moving the samples down costs as much as the whole output, so it's done in batches: once the oldest sample is more
	than TRIM_SLACK of the time span too old, or there are more samples than the maximum, it trims to the time span
	and to TRIM_TARGET of the maximum. The samples are moved so the newest acquisition starts at offset zero, keeping
	offsets and the trigger phase small.

	@param wfm		The output waveform
	@param newest	Offset of the newest acquisition's offset zero
 */
void RollFilter::Trim(SparseAnalogWaveform* wfm, int64_t newest)
{
	size_t len = wfm->size();
	if(len == 0)
		return;

	auto offs = wfm->m_offsets.GetCpuPointer();
	auto durs = wfm->m_durations.GetCpuPointer();
	auto samples = wfm->m_samples.GetCpuPointer();

	double spanTicks = GetSpanTicks(wfm->m_timescale);
	double end = static_cast<double>(offs[len-1] + durs[len-1]);
	int64_t maxSamples = max(m_maxSamples.GetIntVal(), static_cast<int64_t>(1));

	bool tooOld = (offs[0] + durs[0]) < (end - spanTicks * (1 + TRIM_SLACK));
	bool tooMany = static_cast<int64_t>(len) > maxSamples;
	if(!tooOld && !tooMany)
		return;

	//First sample still (at least partly) in the span
	double cutoff = end - spanTicks;
	size_t first = 0;
	if(cutoff > offs[0])
	{
		int64_t icut = static_cast<int64_t>(ceil(cutoff));
		first = lower_bound(offs, offs + len, icut) - offs;

		//Keep a sample which starts before the cutoff but ends after it
		if( (first > 0) && ((offs[first-1] + durs[first-1]) > icut) )
			first --;
	}

	if(tooMany)
	{
		size_t target = max(static_cast<size_t>(maxSamples * TRIM_TARGET), static_cast<size_t>(1));
		if( (len - first) > target)
			first = len - target;
	}

	//Move down, putting the newest acquisition at offset zero
	size_t keep = len - first;
	for(size_t i=0; i<keep; i++)
		offs[i] = offs[i + first] - newest;
	memmove(durs, durs + first, keep * sizeof(int64_t));
	memmove(samples, samples + first, keep * sizeof(float));
	wfm->Resize(keep);

	AddFs(m_gridSec, m_gridFs, newest * wfm->m_timescale);
	wfm->m_triggerPhase += newest * wfm->m_timescale;
}
