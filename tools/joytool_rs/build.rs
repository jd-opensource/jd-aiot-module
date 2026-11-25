fn main() {
    println!("cargo:rerun-if-changed=app.rc");
    println!("cargo:rerun-if-changed=joytool.exe.manifest");
    println!("cargo:rerun-if-changed=../joytool/app.ico");
    embed_resource::compile("app.rc", embed_resource::NONE).manifest_required().unwrap();
}
