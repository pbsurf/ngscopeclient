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
	@brief Declaration of RollFilter
 */
#ifndef RollFilter_h
#define RollFilter_h

/**
	@brief Stitches successive acquisitions of a waveform into one long record that rolls from right to left, like the
	roll mode of a scope or a chart recorder

	The newest acquisition is placed where it is on its input, and older ones extend to the left of it, out to the
	time span. With "Timestamps" placement, each acquisition is placed by its start timestamp, so the dead time between
	acquisitions is a gap in the output (a sample's duration ending before the next sample starts). With "Back to back"
	placement, each acquisition starts where the previous one ended, for gap free sources or drivers with coarse
	timestamps.
 */
class RollFilter : public Filter
{
public:
	RollFilter(const std::string& color);

	virtual void Refresh(vk::raii::CommandBuffer& cmdBuf, std::shared_ptr<QueueHandle> queue) override;

	virtual void ClearSweeps() override;
	virtual bool ShouldPersistWaveform() override;

	static std::string GetProtocolName();

	PROTOCOL_DECODER_INITPROC(RollFilter)

	enum Placement
	{
		PLACE_TIMESTAMPS,
		PLACE_BACK_TO_BACK
	};

protected:
	void Append(WaveformBase* din);
	void Trim(SparseAnalogWaveform* wfm, int64_t newest);
	double GetSpanTicks(int64_t timescale);

	///@brief Longest time span, in fs (an hour)
	static constexpr double MAX_SPAN_FS = 3600.0 * FS_PER_SECOND;

	///@brief How much older than the time span (as a fraction of it) the oldest sample gets before trimming
	static constexpr double TRIM_SLACK = 0.25;

	///@brief Fraction of the maximum number of samples to trim to when it's exceeded
	static constexpr double TRIM_TARGET = 0.8;
	void OnPlacementChanged();

	FilterParameter& m_span;
	FilterParameter& m_maxSamples;
	FilterParameter& m_placement;

	/**
		@brief Start time of the input waveform last appended: seconds, then femtoseconds plus trigger phase

		Each acquisition is appended once, however often the filter is refreshed.
	 */
	time_t m_lastInputSec;
	int64_t m_lastInputFs;
	bool m_lastInputValid;

	/**
		@brief Time of offset zero in the output: seconds, then femtoseconds

		Moved by a whole number of samples at a time (when Trim() moves the samples), so acquisitions are placed
		relative to each other without accumulating rounding errors.
	 */
	time_t m_gridSec;
	int64_t m_gridFs;
	bool m_gridValid;
};

#endif
