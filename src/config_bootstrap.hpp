#pragma once

#include <cerrno>
#include <fcntl.h>
#include <string>
#include <unistd.h>

enum class ConfigBootstrapResult { created, already_exists, failed };

inline ConfigBootstrapResult create_config_if_missing(const std::string& path,
		const std::string& contents,int& error) {
	error=0;
	int fd=::open(path.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0644);
	if(fd<0) {
		error=errno;
		return error==EEXIST?ConfigBootstrapResult::already_exists:ConfigBootstrapResult::failed;
	}

	size_t written=0;
	while(written<contents.size()) {
		ssize_t result=::write(fd,contents.data()+written,contents.size()-written);
		if(result<0 && errno==EINTR) continue;
		if(result<=0) {
			error=result<0?errno:EIO;
			::close(fd);
			::unlink(path.c_str());
			return ConfigBootstrapResult::failed;
		}
		written+=static_cast<size_t>(result);
	}
	if(::close(fd)<0) {
		error=errno;
		::unlink(path.c_str());
		return ConfigBootstrapResult::failed;
	}
	return ConfigBootstrapResult::created;
}
