//! dustinc-clif <in.clif> <out.obj>: compiles the Cranelift IR written by dustinc
//! into an object file for this machine.

use std::collections::HashMap;
use std::error::Error;

use cranelift_codegen::ir::{ExternalName, Function, GlobalValueData, UserExternalName};
use cranelift_codegen::settings::{self, Configurable};
use cranelift_codegen::Context;
use cranelift_module::{default_libcall_names, DataId, FuncId, Linkage, Module};
use cranelift_object::{ObjectBuilder, ObjectModule};

fn main() {
    let args: Vec<String> = std::env::args().collect();
    if args.len() != 3 {
        eprintln!("usage: dustinc-clif <in.clif> <out.obj>");
        std::process::exit(2);
    }
    if let Err(error) = compile(&args[1], &args[2]) {
        eprintln!("dustinc-clif: {error}");
        std::process::exit(1);
    }
}

fn testcase(name: &ExternalName) -> Result<String, Box<dyn Error>> {
    match name {
        ExternalName::TestCase(t) => Ok(String::from_utf8(t.raw().to_vec())?),
        other => Err(format!("unexpected name {other:?}").into()),
    }
}

fn compile(input: &str, output: &str) -> Result<(), Box<dyn Error>> {
    let text = std::fs::read_to_string(input)?;
    let functions: Vec<Function> =
        cranelift_reader::parse_functions(&text).map_err(|e| e.to_string())?;

    let mut flags = settings::builder();
    flags.set("opt_level", "speed")?;
    flags.set("is_pic", if cfg!(windows) { "false" } else { "true" })?;
    let isa = cranelift_native::builder()?.finish(settings::Flags::new(flags))?;
    let builder = ObjectBuilder::new(isa, "dustinc", default_libcall_names())?;
    let mut module = ObjectModule::new(builder);

    // Declare everything defined here first; the rest comes from the C file.
    let mut defined: HashMap<String, FuncId> = HashMap::new();
    for function in &functions {
        let name = function.name.to_string().trim_start_matches('%').to_string();
        // The C file calls dust_entry and the functions threads start in.
        let id = module.declare_function(&name, Linkage::Export, &function.signature)?;
        defined.insert(name, id);
    }
    let mut imported: HashMap<String, FuncId> = HashMap::new();
    let mut data: HashMap<String, DataId> = HashMap::new();

    for mut function in functions {
        let name = function.name.to_string().trim_start_matches('%').to_string();
        let id = defined[&name];

        let callees: Vec<_> = function
            .dfg
            .ext_funcs
            .iter()
            .map(|(r, f)| (r, f.name.clone(), f.signature))
            .collect();
        for (reference, external, signature) in callees {
            let callee = testcase(&external)?;
            let target = match defined.get(&callee).or_else(|| imported.get(&callee)) {
                Some(&found) => found,
                None => {
                    let signature = function.dfg.signatures[signature].clone();
                    let found = module.declare_function(&callee, Linkage::Import, &signature)?;
                    imported.insert(callee.clone(), found);
                    found
                }
            };
            let user = function.declare_imported_user_function(UserExternalName {
                namespace: 0,
                index: target.as_u32(),
            });
            let entry = &mut function.dfg.ext_funcs[reference];
            entry.name = ExternalName::user(user);
            // Functions of this object are near; C may be anywhere in the program.
            entry.colocated = defined.contains_key(&callee);
        }

        let globals: Vec<_> = function
            .global_values
            .iter()
            .filter_map(|(r, g)| match g {
                GlobalValueData::Symbol { name, .. } => Some((r, name.clone())),
                _ => None,
            })
            .collect();
        for (reference, external) in globals {
            let symbol = testcase(&external)?;
            let target = match data.get(&symbol) {
                Some(&found) => found,
                None => {
                    let found = module.declare_data(&symbol, Linkage::Import, true, false)?;
                    data.insert(symbol, found);
                    found
                }
            };
            let user = function.declare_imported_user_function(UserExternalName {
                namespace: 1,
                index: target.as_u32(),
            });
            if let GlobalValueData::Symbol { name, colocated, .. } =
                &mut function.global_values[reference]
            {
                *name = ExternalName::user(user);
                *colocated = false;
            }
        }

        let mut context = Context::for_function(function);
        module
            .define_function(id, &mut context)
            .map_err(|e| format!("{name}: {e:?}"))?;
    }

    std::fs::write(output, module.finish().emit()?)?;
    Ok(())
}
