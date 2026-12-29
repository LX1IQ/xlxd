/*************************************************************************
 ** Copyright (C) 2014 Jan Pedersen <jp@jp-embedded.com>
 ** 
 ** Copyright (c) 2026 Luc Engelmann (LX1IQ)
 ** Maintenance and further development of XLX.
 ** 
 ** This program is free software: you can redistribute it and/or modify
 ** it under the terms of the GNU General Public License as published by
 ** the Free Software Foundation, either version 3 of the License, or
 ** (at your option) any later version.
 ** 
 ** This program is distributed in the hope that it will be useful,
 ** but WITHOUT ANY WARRANTY; without even the implied warranty of
 ** MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 ** GNU General Public License for more details.
 ** 
 ** You should have received a copy of the GNU General Public License
 ** along with this program.  If not, see <http://www.gnu.org/licenses/>.
 *************************************************************************/

#ifndef __csyslog_h
#define __csyslog_h

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <iostream>
#include <streambuf>

// Include system syslog to get LOG_* constants
#include <syslog.h>

namespace csyslog {
// Re-declare syslog function for our use
using ::syslog;
using ::openlog;
using ::closelog;
}

namespace syslogns
{
	struct level {
		enum pri {
			emerg   = LOG_EMERG, 	// A panic condition
			alert   = LOG_ALERT, 	// A condition that should be corrected
			critical= LOG_CRIT, 	// Critical condition, e.g, hard device error
			error   = LOG_ERR, 	// Errors
			warning = LOG_WARNING, 	// Warning messages
			notice  = LOG_NOTICE, 	// Possibly be handled specially
			info    = LOG_INFO, 	// Informational
			debug   = LOG_DEBUG 	// For debugging program
		};
	};

	enum stream { out, err, log, streams };

	// Text of one thread for one stream that is not sent yet. Without constructor
	// and destructor its memory is valid as long as the thread itself, for the main
	// thread also while static objects are destroyed.
	struct text
	{
		char data[4096];	// longest unfinished line, a longer one is sent in parts
		std::size_t size;

		void send(int level, std::size_t count)
		{
			if (count == 0) return;
			csyslog::syslog(level, "%.*s", static_cast<int>(count), data);
			size -= count;
			std::memmove(data, data + count, size);
		}

		void sendLines(int level)
		{
			std::size_t count = size;
			while (count != 0 && data[count - 1] != '\n') --count;
			send(level, count);
		}

		void add(int level, const char *s, std::size_t count)
		{
			while (count != 0) {
				if (size == sizeof(data)) sendLines(level);
				if (size == sizeof(data)) send(level, size);
				const std::size_t part = std::min(count, sizeof(data) - size);
				std::memcpy(data + size, s, part);
				size += part;
				s += part;
				count -= part;
			}
		}
	};

	// Each thread has its own texts. Threads never share one, so no lock is needed.
	struct texts
	{
		text of[streams];
		bool used;
		bool ended;

		static texts &mine() { static thread_local texts t; return t; }
	};

	inline int levelOf(int stream) { return stream == out ? level::info : level::error; }

	// Sends the unfinished lines when their thread ends. What static objects write
	// after that is sent with every flush, because nobody else would send the rest.
	struct finish
	{
		~finish()
		{
			texts &t = texts::mine();
			t.ended = true;
			for (int i = 0; i < streams; ++i) t.of[i].send(levelOf(i), t.of[i].size);
		}
	};

	// Only complete lines are sent to the system log. The object itself has no data
	// that changes, all threads can use it at the same time.
	class streambuf : public std::streambuf
	{
		const stream _stream;

		public:

		explicit streambuf(stream s) : _stream(s) { }

		protected:

		int sync()
		{
			texts &t = texts::mine();
			text &mine = t.of[_stream];
			if (t.ended) mine.send(levelOf(_stream), mine.size);
			else mine.sendLines(levelOf(_stream));
			return 0;
		}

		std::streamsize xsputn(const char *s, std::streamsize count)
		{
			texts &t = texts::mine();
			if (!t.used) {
				t.used = true;
				static thread_local finish atThreadEnd;
				(void)atThreadEnd;
			}
			t.of[_stream].add(levelOf(_stream), s, static_cast<std::size_t>(count));
			return count;
		}

		int_type overflow(int_type c)
		{
			if (traits_type::eq_int_type(c, traits_type::eof())) sync();
			else {
				const char one = traits_type::to_char_type(c);
				xsputn(&one, 1);
			}
			return traits_type::not_eof(c);
		}

	};

	// Sends a standard stream to the system log until the process ends. The buffer is
	// never destroyed and the stream is not switched back: threads and static objects
	// can still write after main() has returned. Call it before other threads start.
	inline void redirect(std::ostream &src)
	{
		src.rdbuf(new streambuf(&src == &std::cout ? out : &src == &std::cerr ? err : log));
		// std::cerr flushes after every single <<, which is not the end of a line
		src.unsetf(std::ios::unitbuf);
		// a stream stores its fill character when it is first used, do that before
		// other threads start
		src.fill();
	}
}

#endif



