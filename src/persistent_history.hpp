#pragma once

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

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
	int input=::open(path.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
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
		if(begin<contents.size()) records.emplace_back(contents.substr(begin));
	} else if(errno!=ENOENT) {
		error=errno;
		return false;
	}

	records.push_back(event);
	size_t total=0;
	for(const auto& record:records) total+=record.size()+1;
	while(!records.empty() && (records.size()>max_events || total>max_bytes)) {
		total-=records.front().size()+1;
		records.erase(records.begin());
	}
	if(records.empty()) { error=EFBIG; return false; }

	const std::string temporary=path+".tmp";
	int output=::open(temporary.c_str(),O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC|O_NOFOLLOW,0600);
	if(output<0) { error=errno; return false; }
	for(const auto& record:records) {
		std::string line=record+"\n";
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
	int fd=::open(path.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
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
