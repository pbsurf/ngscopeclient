/***********************************************************************************************************************
*                                                                                                                      *
* libscopehal                                                                                                          *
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
	@brief Implementation of IIOLibContext
	@ingroup sdrdrivers
 */

#ifdef HAS_IIO

//Must come before scopehal.h so winsock2.h is included before windows.h
#include "../third_party/cpp-httplib/httplib.h"

#include "scopehal.h"
#include "IIOLibContext.h"
#include <iio.h>

using namespace std;

//Address of a PlutoSDR's network interface, unless it's been changed in its config.txt
static const char* g_plutoDefaultHost = "192.168.2.1";

//Where the calibration is on the web server of a PlutoSDR
static const char* g_calibrationPath = "/calibration.json";

//How long to wait for the web server to accept a connection, and for the whole request. It takes a few ms when the
//radio is there, so this is only about not holding things up for long when it isn't.
static const chrono::milliseconds g_httpConnectTimeout(500);
static const chrono::milliseconds g_httpMaxTimeout(1000);

//Largest reply we accept
static const size_t g_httpMaxReply = 256 * 1024;

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Construction / destruction

IIOLibContext::IIOLibContext(const string& uri, iio_context* ctx)
	: m_communicationError(false)
	, m_uri(uri)
	, m_ctx(ctx)
	, m_rxBuf(nullptr)
	, m_rxDepth(0)
	, m_rxKernelBuffers(0)
	, m_rxRaw(false)
{
}

IIOLibContext::~IIOLibContext()
{
	//The buffer belongs to the context, so has to go first
	StopCapture();
	iio_context_destroy(m_ctx);
}

unique_ptr<IIOContext> IIOLibContext::Create(const string& uri)
{
	LogDebug("Opening IIO context %s\n", uri.c_str());

	errno = 0;
	auto ctx = iio_create_context_from_uri(uri.c_str());
	if(!ctx)
	{
		LogError("Failed to open IIO context \"%s\": %s\n", uri.c_str(), strerror(errno));
		return nullptr;
	}

	//Can't use make_unique because the constructor is protected
	return unique_ptr<IIOContext>(new IIOLibContext(uri, ctx));
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Context info

string IIOLibContext::GetUri()
{
	return m_uri;
}

string IIOLibContext::GetDescription()
{
	lock_guard<recursive_mutex> lock(m_mutex);

	auto desc = iio_context_get_description(m_ctx);
	return desc ? desc : "";
}

map<string, string> IIOLibContext::GetAttributes()
{
	lock_guard<recursive_mutex> lock(m_mutex);

	map<string, string> ret;
	unsigned int n = iio_context_get_attrs_count(m_ctx);
	for(unsigned int i=0; i<n; i++)
	{
		const char* name = nullptr;
		const char* value = nullptr;
		if( (iio_context_get_attr(m_ctx, i, &name, &value) == 0) && name)
			ret[name] = value ? value : "";
	}
	return ret;
}

/**
	@brief Reads calibration.json from the web server of a PlutoSDR

	IIO has no way to read files, but a PlutoSDR also has a network interface (over the same USB cable), with a web server
	for its info page. The calibration has to be put there by a script on the radio, see the manual.
 */
string IIOLibContext::ReadStoredCalibration()
{
	auto attrs = GetAttributes();
	if(attrs["hw_model"].find("PlutoSDR") == string::npos)
		return "";

	//If we're connected over the network libiio tells us the address. Over USB we don't know it, but it's nearly always
	//the default. If that's some other radio the serial number won't match, so its calibration won't be used.
	string host = attrs["ip,ip-addr"];
	if(host.empty())
	{
		if(m_uri.find("usb:") != 0)
			return "";
		host = g_plutoDefaultHost;
	}

	httplib::Client client(host, 80);
	client.set_connection_timeout(g_httpConnectTimeout);
	client.set_max_timeout(g_httpMaxTimeout);
	client.set_payload_max_length(g_httpMaxReply);
	auto res = client.Get(g_calibrationPath);
	if(res && (res->status == httplib::StatusCode::OK_200))
		return res->body;

	//A PlutoSDR always has a web server, so not being able to connect right away isn't normal
	if(res.error() == httplib::Error::Connection)
	{
		LogWarning("Couldn't connect to http://%s to look for a calibration (is a firewall blocking this program?)\n",
			host.c_str());
	}
	else
	{
		LogDebug("No calibration found at http://%s%s (%s)\n", host.c_str(), g_calibrationPath,
			res ? ("status " + to_string(res->status)).c_str() : httplib::to_string(res.error()).c_str());
	}
	return "";
}

vector<string> IIOLibContext::GetDeviceNames()
{
	lock_guard<recursive_mutex> lock(m_mutex);

	vector<string> ret;
	unsigned int n = iio_context_get_devices_count(m_ctx);
	for(unsigned int i=0; i<n; i++)
	{
		auto dev = iio_context_get_device(m_ctx, i);

		//Devices might not have a name, fall back to the ID if so
		auto name = iio_device_get_name(dev);
		ret.push_back(name ? name : iio_device_get_id(dev));
	}
	return ret;
}

bool IIOLibContext::HasDevice(const string& dev)
{
	lock_guard<recursive_mutex> lock(m_mutex);
	return iio_context_find_device(m_ctx, dev.c_str()) != nullptr;
}

bool IIOLibContext::HasChannel(const string& dev, const string& chan, bool output)
{
	lock_guard<recursive_mutex> lock(m_mutex);

	auto d = iio_context_find_device(m_ctx, dev.c_str());
	if(!d)
		return false;
	return iio_device_find_channel(d, chan.c_str(), output) != nullptr;
}

bool IIOLibContext::HasChannelAttr(const string& dev, const string& chan, bool output, const string& attr)
{
	lock_guard<recursive_mutex> lock(m_mutex);

	auto d = iio_context_find_device(m_ctx, dev.c_str());
	auto c = d ? iio_device_find_channel(d, chan.c_str(), output) : nullptr;
	return c && iio_channel_find_attr(c, attr.c_str());
}

/**
	@brief Finds IIO devices attached by USB

	Network devices are not scanned, they need DNS-SD support and can take a long time to time out.
 */
vector<pair<string, string> > IIOLibContext::Scan()
{
	vector<pair<string, string> > ret;

	if(!iio_has_backend("usb"))
		return ret;

	auto scan = iio_create_scan_context("usb", 0);
	if(!scan)
		return ret;

	struct iio_context_info** info = nullptr;
	ssize_t n = iio_scan_context_get_info_list(scan, &info);
	for(ssize_t i=0; i<n; i++)
	{
		auto uri = iio_context_info_get_uri(info[i]);
		auto desc = iio_context_info_get_description(info[i]);
		if(uri)
			ret.push_back(pair<string, string>(uri, desc ? desc : ""));
	}

	if(info)
		iio_context_info_list_free(info);
	iio_scan_context_destroy(scan);

	return ret;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Attribute access

/**
	@brief Updates m_communicationError from the result of a libiio call that talks to the device

	@param ret	Return value (negative error code on failure)
 */
void IIOLibContext::CheckResult(int64_t ret)
{
	bool lost = false;
	switch(-ret)
	{
		case EIO:
		case ENODEV:
		case ENXIO:
		case EPIPE:
		case ETIMEDOUT:
		case ENOTCONN:
		case ECONNRESET:
		case ECONNABORTED:
		case EHOSTUNREACH:
		case ENETUNREACH:
		case ENETDOWN:
			lost = true;
			break;

		//Success, or the device answered that it didn't like what we asked for
		default:
			break;
	}

	//Network errors on Windows can also be Winsock error codes, which start at 10000
	#ifdef _WIN32
	if(ret <= -10000)
		lost = true;
	#endif

	m_communicationError = lost;
}

/**
	@brief Converts the result of a libiio attribute read into a string

	@param ret		Return value of iio_*_attr_read()
	@param buf		Buffer passed to iio_*_attr_read()
	@param len		Size of buf
	@param what		Description of the attribute (for logging)
	@param value	Output string
 */
static bool FinishRead(ssize_t ret, char* buf, size_t len, const string& what, string& value)
{
	if(ret < 0)
	{
		LogError("Failed to read IIO attribute %s: %s\n", what.c_str(), strerror(-ret));
		return false;
	}

	//Make sure we're terminated no matter what the backend did, then trim trailing whitespace
	buf[len-1] = '\0';
	value = buf;
	while(!value.empty() && isspace(value.back()))
		value.pop_back();
	return true;
}

static bool FinishWrite(ssize_t ret, const string& what, const string& value)
{
	if(ret < 0)
	{
		LogError("Failed to write IIO attribute %s = \"%s\": %s\n", what.c_str(), value.c_str(), strerror(-ret));
		return false;
	}
	return true;
}

bool IIOLibContext::ReadDeviceAttr(const string& dev, const string& attr, string& value)
{
	lock_guard<recursive_mutex> lock(m_mutex);

	auto d = iio_context_find_device(m_ctx, dev.c_str());
	if(!d)
	{
		LogError("IIO device \"%s\" not found\n", dev.c_str());
		return false;
	}

	char buf[8192] = {0};
	auto ret = iio_device_attr_read(d, attr.c_str(), buf, sizeof(buf));
	CheckResult(ret);
	return FinishRead(ret, buf, sizeof(buf),
		dev + "/" + attr, value);
}

bool IIOLibContext::WriteDeviceAttr(const string& dev, const string& attr, const string& value)
{
	lock_guard<recursive_mutex> lock(m_mutex);

	auto d = iio_context_find_device(m_ctx, dev.c_str());
	if(!d)
	{
		LogError("IIO device \"%s\" not found\n", dev.c_str());
		return false;
	}

	auto ret = iio_device_attr_write(d, attr.c_str(), value.c_str());
	CheckResult(ret);
	return FinishWrite(ret, dev + "/" + attr, value);
}

bool IIOLibContext::ReadChannelAttr(
	const string& dev, const string& chan, bool output, const string& attr, string& value)
{
	lock_guard<recursive_mutex> lock(m_mutex);

	auto d = iio_context_find_device(m_ctx, dev.c_str());
	auto c = d ? iio_device_find_channel(d, chan.c_str(), output) : nullptr;
	if(!c)
	{
		LogError("IIO channel \"%s/%s\" (%s) not found\n", dev.c_str(), chan.c_str(), output ? "out" : "in");
		return false;
	}

	char buf[8192] = {0};
	auto ret = iio_channel_attr_read(c, attr.c_str(), buf, sizeof(buf));
	CheckResult(ret);
	return FinishRead(ret, buf, sizeof(buf),
		dev + "/" + chan + "/" + attr, value);
}

bool IIOLibContext::WriteChannelAttr(
	const string& dev, const string& chan, bool output, const string& attr, const string& value)
{
	lock_guard<recursive_mutex> lock(m_mutex);

	auto d = iio_context_find_device(m_ctx, dev.c_str());
	auto c = d ? iio_device_find_channel(d, chan.c_str(), output) : nullptr;
	if(!c)
	{
		LogError("IIO channel \"%s/%s\" (%s) not found\n", dev.c_str(), chan.c_str(), output ? "out" : "in");
		return false;
	}

	auto ret = iio_channel_attr_write(c, attr.c_str(), value.c_str());
	CheckResult(ret);
	return FinishWrite(ret,
		dev + "/" + chan + "/" + attr, value);
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Direct register access

bool IIOLibContext::HasRegisterAccess(const string& dev)
{
	lock_guard<recursive_mutex> lock(m_mutex);

	//libiio does register access through this debug attribute
	auto d = iio_context_find_device(m_ctx, dev.c_str());
	return d && iio_device_find_debug_attr(d, "direct_reg_access");
}

bool IIOLibContext::ReadRegister(const string& dev, uint32_t addr, uint32_t& value)
{
	lock_guard<recursive_mutex> lock(m_mutex);

	auto d = iio_context_find_device(m_ctx, dev.c_str());
	if(!d)
	{
		LogError("IIO device \"%s\" not found\n", dev.c_str());
		return false;
	}

	int ret = iio_device_reg_read(d, addr, &value);
	CheckResult(ret);
	if(ret < 0)
	{
		LogError("Failed to read IIO register %s/0x%03x: %s\n", dev.c_str(), addr, strerror(-ret));
		return false;
	}
	return true;
}

bool IIOLibContext::WriteRegister(const string& dev, uint32_t addr, uint32_t value)
{
	lock_guard<recursive_mutex> lock(m_mutex);

	auto d = iio_context_find_device(m_ctx, dev.c_str());
	if(!d)
	{
		LogError("IIO device \"%s\" not found\n", dev.c_str());
		return false;
	}

	int ret = iio_device_reg_write(d, addr, value);
	CheckResult(ret);
	if(ret < 0)
	{
		LogError("Failed to write IIO register %s/0x%03x = 0x%02x: %s\n", dev.c_str(), addr, value, strerror(-ret));
		return false;
	}
	return true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Streaming

bool IIOLibContext::CaptureBlock(
	const string& dev,
	const vector<string>& channels,
	size_t depth,
	size_t kernelBuffers,
	size_t discard,
	const function<void(const IIOSampleBlock&)>& consume)
{
	lock_guard<recursive_mutex> lock(m_mutex);

	//Set up a new buffer if we don't have one for this capture already.
	//(a new buffer has nothing out of date in it, so there's nothing to discard)
	if( !m_rxBuf || (dev != m_rxDevName) || (channels != m_rxChannelNames) || (depth != m_rxDepth) ||
		(kernelBuffers != m_rxKernelBuffers) )
	{
		StopCapture();
		if(!StartCapture(dev, channels, depth, kernelBuffers))
			return false;
		discard = 0;
	}

	//Throw away anything that's out of date, then keep the last block
	for(size_t i=0; i<=discard; i++)
	{
		auto ret = iio_buffer_refill(m_rxBuf);
		CheckResult(ret);
		if(ret < 0)
		{
			//Start over with a new buffer next time, in case this one is broken
			LogError("Failed to read IIO buffer from %s: %s\n", dev.c_str(), strerror(-ret));
			StopCapture();
			return false;
		}
	}

	IIOSampleBlock block;
	block.depth = depth;

	//Use the samples where they are if we can. Copying them out with iio_channel_read() is a function call per sample.
	if(m_rxRaw)
	{
		block.step = iio_buffer_step(m_rxBuf) / sizeof(int16_t);
		auto start = static_cast<const int16_t*>(iio_buffer_start(m_rxBuf));
		auto end = static_cast<const int16_t*>(iio_buffer_end(m_rxBuf));
		size_t got = (block.step > 0) ? (end - start) / block.step : 0;
		if(got < depth)
		{
			LogError("Short read from IIO device %s (got %zu of %zu samples)\n", dev.c_str(), got, depth);
			return false;
		}
		for(auto c : m_rxChannels)
			block.first.push_back(static_cast<const int16_t*>(iio_buffer_first(m_rxBuf, c)));
	}

	//Otherwise have libiio convert them to host format
	else
	{
		block.step = 1;
		m_rxConverted.resize(m_rxChannels.size());
		for(size_t i=0; i<m_rxChannels.size(); i++)
		{
			auto& data = m_rxConverted[i];
			data.resize(depth);
			size_t expected = depth * sizeof(int16_t);
			size_t got = iio_channel_read(m_rxChannels[i], m_rxBuf, data.data(), expected);
			if(got != expected)
			{
				LogError("Short read from IIO channel %s/%s (got %zu of %zu bytes)\n",
					dev.c_str(), channels[i].c_str(), got, expected);
				return false;
			}
			block.first.push_back(data.data());
		}
	}

	consume(block);
	return true;
}

/**
	@brief Checks if samples of a channel can be used as they are in the buffer, without converting them

	That's the case if they're 16 bits, host endian, already sign extended (or the full 16 bits), and not shifted.
 */
static bool IsHostFormat(const iio_data_format* fmt)
{
	uint16_t one = 1;
	uint8_t firstByte;
	memcpy(&firstByte, &one, 1);
	bool hostIsLittleEndian = (firstByte == 1);

	return (fmt->length == 16) && (fmt->repeat <= 1) && fmt->is_fully_defined && (fmt->shift == 0) &&
		(fmt->is_be != hostIsLittleEndian);
}

/**
	@brief Enables the channels to capture and opens a buffer for them

	@param dev				Device to capture from
	@param channels			Channel IDs to capture
	@param depth			Number of samples per block
	@param kernelBuffers	Number of blocks the kernel can queue up

	@return					True on success, false on failure (details are logged)
 */
bool IIOLibContext::StartCapture(
	const string& dev,
	const vector<string>& channels,
	size_t depth,
	size_t kernelBuffers)
{
	auto d = iio_context_find_device(m_ctx, dev.c_str());
	if(!d)
	{
		LogError("IIO device \"%s\" not found\n", dev.c_str());
		return false;
	}

	//Start with everything off, then turn on only what we were asked for
	unsigned int nchans = iio_device_get_channels_count(d);
	for(unsigned int i=0; i<nchans; i++)
		iio_channel_disable(iio_device_get_channel(d, i));

	vector<iio_channel*> chans;
	for(auto& name : channels)
	{
		auto c = iio_device_find_channel(d, name.c_str(), false);
		if(!c || !iio_channel_is_scan_element(c))
		{
			LogError("IIO device \"%s\" has no input scan element \"%s\"\n", dev.c_str(), name.c_str());
			return false;
		}

		//We only handle 16 bit samples (12 bit ADCs like the AD936x are stored in 16 bits)
		auto fmt = iio_channel_get_data_format(c);
		if( (fmt->length != 16) || (fmt->repeat > 1) )
		{
			LogError("IIO channel %s/%s has an unsupported sample format (%u bits, repeat %u)\n",
				dev.c_str(), name.c_str(), fmt->length, fmt->repeat);
			return false;
		}

		chans.push_back(c);
	}
	for(auto c : chans)
		iio_channel_enable(c);

	//Not fatal if the device won't take this many, it'll just use what it has
	auto ret = iio_device_set_kernel_buffers_count(d, kernelBuffers);
	if(ret < 0)
		LogWarning("Couldn't use %zu kernel buffers for %s: %s\n", kernelBuffers, dev.c_str(), strerror(-ret));

	errno = 0;
	auto buf = iio_device_create_buffer(d, depth, false);
	int err = buf ? 0 : errno;
	CheckResult(-err);
	if(!buf)
	{
		LogError("Failed to create IIO buffer for %s (%zu samples): %s\n", dev.c_str(), depth, strerror(err));
		for(auto c : chans)
			iio_channel_disable(c);
		return false;
	}

	//See if the samples can be used where they are
	bool raw = true;
	for(auto c : chans)
		raw &= IsHostFormat(iio_channel_get_data_format(c));
	if(!raw)
		LogDebug("IIO device %s has samples that need converting to host format\n", dev.c_str());

	m_rxBuf = buf;
	m_rxDevName = dev;
	m_rxChannelNames = channels;
	m_rxChannels = chans;
	m_rxDepth = depth;
	m_rxKernelBuffers = kernelBuffers;
	m_rxRaw = raw;
	return true;
}

void IIOLibContext::StopCapture()
{
	lock_guard<recursive_mutex> lock(m_mutex);
	if(!m_rxBuf)
		return;

	iio_buffer_destroy(m_rxBuf);
	for(auto c : m_rxChannels)
		iio_channel_disable(c);

	m_rxBuf = nullptr;
	m_rxDevName.clear();
	m_rxChannelNames.clear();
	m_rxChannels.clear();
	m_rxDepth = 0;
	m_rxKernelBuffers = 0;
	m_rxRaw = false;
	m_rxConverted.clear();
}

#endif
