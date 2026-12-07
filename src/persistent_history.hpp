#pragma once

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
#include <cstring>
#include "json.hpp"

// Append one JSONL event while keeping both the record count and file size
// bounded. Rewriting through a temporary file makes each update atomic.
inline bool append_persistent_event(const std::string& path,
		const std::string& event, std::size_t max_events,
		std::size_t max_bytes, int& error) {
	error=0;
	if(path.empty() || event.empty() || event.find('\n')!=std::string::npos ||
		max_events==0 || max_bytes==0) {
		error=EINVAL;
		return false;
	}
	if(event.size()+1>max_bytes) {
		error=EFBIG;
		return false;
	}

	std::vector<std::string> records;
	int input=::open(path.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
	if(input>=0) {
		struct stat st{};
		if(::fstat(input,&st)<0) {
			error=errno;
			::close(input);
			return false;
		}
		if(!S_ISREG(st.st_mode)) {
			error=EINVAL;
			::close(input);
			return false;
		}
		off_t offset=st.st_size>static_cast<off_t>(max_bytes)?st.st_size-static_cast<off_t>(max_bytes):0;
		if(::lseek(input,offset,SEEK_SET)<0) {
			error=errno;
			::close(input);
			return false;
		}
		std::string contents;
		contents.resize(max_bytes);
		size_t used=0;
		while(used<contents.size()) {
			ssize_t n=::read(input,contents.data()+used,contents.size()-used);
			if(n<0 && errno==EINTR) continue;
			if(n<0) { error=errno; ::close(input); return false; }
			if(n==0) break;
			used+=static_cast<size_t>(n);
		}
		::close(input);
		contents.resize(used);
		if(offset>0) {
			auto first=contents.find('\n');
			if(first==std::string::npos) contents.clear();
			else contents.erase(0,first+1);
		}
		size_t begin=0;
		while(begin<contents.size()) {
			auto end=contents.find('\n',begin);
			if(end==std::string::npos) break;
			if(end>begin) records.emplace_back(contents.substr(begin,end-begin));
			begin=end+1;
		}
	} else if(errno!=ENOENT) {
		error=errno;
		return false;
	}

	records.push_back(event);
	size_t total=0;
	for(const auto& record:records) total+=record.size()+1;
	size_t first=0;
	while(records.size()-first>max_events || total>max_bytes)
		total-=records[first++].size()+1;

	std::string temporary=path+".XXXXXX";
	int output=::mkostemp(temporary.data(),O_CLOEXEC);
	if(output<0) { error=errno; return false; }
	for(size_t i=first;i<records.size();++i) {
		std::string line=records[i]+"\n";
		size_t written=0;
		while(written<line.size()) {
			ssize_t n=::write(output,line.data()+written,line.size()-written);
			if(n<0 && errno==EINTR) continue;
			if(n<=0) { error=n<0?errno:EIO; ::close(output); ::unlink(temporary.c_str()); return false; }
			written+=static_cast<size_t>(n);
		}
	}
	if(::fsync(output)<0) { error=errno; ::close(output); ::unlink(temporary.c_str()); return false; }
	if(::close(output)<0) { error=errno; ::unlink(temporary.c_str()); return false; }
	if(::rename(temporary.c_str(),path.c_str())<0) { error=errno; ::unlink(temporary.c_str()); return false; }
	return true;
}

inline std::vector<std::string> read_persistent_events(const std::string& path,
		std::size_t max_bytes) {
	std::vector<std::string> records;
	int fd=::open(path.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
	if(fd<0) return records;
	struct stat st{};
	if(::fstat(fd,&st)<0 || !S_ISREG(st.st_mode)) { ::close(fd); return records; }
	off_t offset=st.st_size>static_cast<off_t>(max_bytes)?st.st_size-static_cast<off_t>(max_bytes):0;
	if(::lseek(fd,offset,SEEK_SET)<0) { ::close(fd); return records; }
	std::string contents(max_bytes,'\0');
	size_t used=0;
	while(used<contents.size()) {
		ssize_t n=::read(fd,contents.data()+used,contents.size()-used);
		if(n<0 && errno==EINTR) continue;
		if(n<=0) break;
		used+=static_cast<size_t>(n);
	}
	::close(fd);
	contents.resize(used);
	if(offset>0) {
		auto first=contents.find('\n');
		if(first==std::string::npos) return records;
		contents.erase(0,first+1);
	}
	size_t begin=0;
	while(begin<contents.size()) {
		auto end=contents.find('\n',begin);
		if(end==std::string::npos) break;
		if(end>begin) records.emplace_back(contents.substr(begin,end-begin));
		begin=end+1;
	}
	return records;
}

inline JSON read_persistent_state(const std::string& path, std::size_t maximum_bytes, int& error) {
	error=0;
	int fd=::open(path.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
	if(fd<0) { if(errno!=ENOENT) error=errno; return JSON(); }
	struct stat st{};
	if(::fstat(fd,&st)<0) { error=errno; ::close(fd); return JSON(); }
	if(!S_ISREG(st.st_mode) || st.st_size<0 || static_cast<std::size_t>(st.st_size)>maximum_bytes) {
		error=EFBIG; ::close(fd); return JSON();
	}
	std::string bytes(static_cast<std::size_t>(st.st_size),'\0'); std::size_t used=0;
	while(used<bytes.size()) { ssize_t n=::read(fd,&bytes[used],bytes.size()-used); if(n<0&&errno==EINTR)continue; if(n<=0){error=n<0?errno:EIO;break;} used+=static_cast<std::size_t>(n); }
	::close(fd); if(error) return JSON();
	try { return JSON::parse(bytes); } catch(...) { error=EINVAL; return JSON(); }
}

inline bool write_persistent_state(const std::string& path, const JSON& state, std::size_t maximum_bytes, int& error) {
	error=0;
	if(path.empty() || path.front()!='/' || path.size()>252) { error=EINVAL; return false; }
	const std::string data=state.dump_minified();
	if(data.empty() || data.size()>maximum_bytes) { error=EFBIG; return false; }
	std::string temporary=path+".XXXXXX";
	int fd=::mkostemp(temporary.data(),O_CLOEXEC);
	if(fd<0) { error=errno; return false; }
	(void)::fchmod(fd,0600);
	std::size_t written=0;
	while(written<data.size()) { ssize_t n=::write(fd,data.data()+written,data.size()-written); if(n<0&&errno==EINTR)continue; if(n<=0){error=n<0?errno:EIO;break;} written+=static_cast<std::size_t>(n); }
	if(!error && ::fsync(fd)<0) error=errno;
	if(::close(fd)<0 && !error) error=errno;
	if(!error && ::rename(temporary.c_str(),path.c_str())<0) error=errno;
	if(error) { ::unlink(temporary.c_str()); return false; }
	const auto slash=path.find_last_of('/');
	const std::string directory=slash==0?"/":path.substr(0,slash);
	int dir=::open(directory.c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC);
	if(dir>=0) { if(::fsync(dir)<0) error=errno; ::close(dir); }
	return error==0;
}
