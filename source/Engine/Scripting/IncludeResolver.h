#pragma once

#include <rscript.h>

class RIncludeResolver : public rscript::IIncludeResolver
{
public:

	bool Resolve(const  rscript::IncludeRequest& request, rscript::SourceFile& out, std::vector<std::string>& attempted) override;

private:

};

