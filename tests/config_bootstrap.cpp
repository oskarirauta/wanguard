#include "config_bootstrap.hpp"
#include <cassert>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <unistd.h>

int main() {
	char directory[]="/tmp/wanguard-config-XXXXXX";
	assert(::mkdtemp(directory));
	const std::string path=std::string(directory)+"/wanguard";
	const std::string contents="config monitor 'main'\n\toption enabled '0'\n";
	int error=0;
	assert(create_config_if_missing(path,contents,error)==ConfigBootstrapResult::created);
	assert(error==0);
	std::ifstream input(path);
	assert(std::string(std::istreambuf_iterator<char>(input),{})==contents);
	assert(create_config_if_missing(path,"must not overwrite",error)==ConfigBootstrapResult::already_exists);
	std::ifstream unchanged(path);
	assert(std::string(std::istreambuf_iterator<char>(unchanged),{})==contents);
	assert(::unlink(path.c_str())==0);
	assert(::rmdir(directory)==0);
}
