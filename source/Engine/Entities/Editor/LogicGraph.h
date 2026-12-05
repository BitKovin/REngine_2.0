#pragma once

// logic_graph: runs a script the node editor generated (<name>.g.rscript). Level keyvalues:
//   script        path of the generated script inside the game data (".g.rscript")
//   var_<symbol>  value of an exposed graph variable, set before OnScriptInitialized / OnStart run
// Does nothing when the engine is built without rscript.

#include "../../Entity.h"
#include "../../Scripting/ScriptHost.h"

#ifdef ENGINE_HAS_RSCRIPT
#include <rscript.h>
#include "../../FileSystem/FileSystem.h"
#endif

class LogicGraph : public Entity
{
public:

	std::string scriptPath = "";
	std::map<std::string, std::string> variables;

	void FromData(EntityData data)
	{
		Entity::FromData(data);

		scriptPath = data.GetPropertyString("script", scriptPath);
		for (const auto& kv : data.Properties)
			if (kv.first.rfind("var_", 0) == 0) variables[kv.first.substr(4)] = kv.second;
	}

#ifdef ENGINE_HAS_RSCRIPT
	std::unique_ptr<rscript::Instance> instance;

	void Start()
	{
		Entity::Start();
		if (scriptPath.empty()) return;

		const std::string source = FileSystemEngine::ReadFile(scriptPath);
		if (source.empty()) { std::fprintf(stderr, "logic_graph: cannot read '%s'\n", scriptPath.c_str()); return; }

		Run(source);
	}

	// Compiles and starts generated script text (what Start does with the file's content).
	bool Run(const std::string& source)
	{
		rs::ScriptHost& host = rs::ScriptHost::Shared();
		std::string errors;
		auto module = host.Compile(source, &errors);
		if (!module) { std::fprintf(stderr, "logic_graph '%s': compile failed:\n%s\n", scriptPath.c_str(), errors.c_str()); return false; }
		instance = host.Instantiate(module, this, scriptPath);
		if (!instance) { std::fprintf(stderr, "logic_graph '%s': could not create the instance\n", scriptPath.c_str()); return false; }

		for (const auto& kv : variables) ApplyVariable(kv.first, kv.second);
		if (instance->Find("OnScriptInitialized").Valid()) instance->Call("OnScriptInitialized");
		const rscript::FunctionHandle start = instance->Find("OnStart");
		if (start.Valid())
		{
			const rscript::FunctionInfo* fi = instance->GetFunction(start);
			if (fi && fi->IsCoroutine()) { rscript::TaskId t = 0; instance->StartCoroutineValues(start, nullptr, 0, &t); }
			else instance->InvokeValues(start, nullptr, 0);
		}
		return true;
	}

	void Update()
	{
		if (instance) instance->UpdateCoroutines(Time::DeltaTime);
	}

	void Destroy()
	{
		Release();
		Entity::Destroy();
	}

	~LogicGraph() { Release(); }

private:

	void Release()
	{
		if (!instance) return;
		rs::ScriptHost::ReleaseSubscriptions(instance.get());
		instance.reset();
	}

	// the keyvalue text is converted to the type the global already has
	void ApplyVariable(const std::string& name, const std::string& text)
	{
		rscript::ScriptValue current;
		if (!instance->GetGlobalValue(name, current)) { std::fprintf(stderr, "logic_graph: no variable '%s'\n", name.c_str()); return; }
		rscript::ScriptValue v;
		switch (current.kind)
		{
		case rscript::ScriptValue::Kind::Bool: v = rscript::ScriptValue::Bool(text == "1" || text == "true"); break;
		case rscript::ScriptValue::Kind::Float: v = rscript::ScriptValue::Float(std::strtof(text.c_str(), nullptr)); break;
		case rscript::ScriptValue::Kind::Double: v = rscript::ScriptValue::Double(std::strtod(text.c_str(), nullptr)); break;
		case rscript::ScriptValue::Kind::String: v = rscript::ScriptValue::String(text); break;
		case rscript::ScriptValue::Kind::UInt: v = rscript::ScriptValue::UInt(std::strtoull(text.c_str(), nullptr, 10)); break;
		default: v = rscript::ScriptValue::Int(std::strtoll(text.c_str(), nullptr, 10)); break;
		}
		std::string err;
		if (!instance->SetGlobalValue(name, v, &err)) std::fprintf(stderr, "logic_graph: variable '%s': %s\n", name.c_str(), err.c_str());
	}
#endif
};
