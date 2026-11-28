func help() {
    std.out("xkern shell 1.0")
    std.out("help          show this list")
    std.out("ls [path]     list a directory")
    std.out("cd [path]     change directory")
    std.out("pwd           print working directory")
    std.out("cat <file>    print a file")
    std.out("echo [text]   print text")
    std.out("uname         print kernel version")
    std.out("whoami        print current user")
    std.out("apps          list /Applications")
    std.out("run <app>     start an app bundle (name or path)")
    std.out("exit          leave the shell")
    return 0
}

func login() {
    string pass = ""
    string linep = ""
    int p=0
    std.out("XkernOS login control")
    while (1){
        linep=std.ins("enter password: ")
        n = std.argc(linep)
            if (p>0){
            pass = std.arg(linep,0)
            if(std.streq(pass,"root0")){
                main()
            }
        }
    }
    login()
}

func main() {
    string line = ""
    string cmd = ""
    string arg = ""
    int n = 0

    std.out("xkern shell 1.0")
    std.out("type help for commands")

    while (1) {
        line = std.ins("[user]~ ")
        n = std.argc(line)

        if (n > 0) {
            cmd = std.arg(line, 0)

            if (std.streq(cmd, "exit")) {
                std.out("logout")
                return 0
            }
            if (std.streq(cmd, "help")) {
                help()
            } else if (std.streq(cmd, "ls")) {
                if (n > 1) {
                    arg = std.arg(line, 1)
                    std.ls(arg)
                } else {
                    std.ls("")
                }
            } else if (std.streq(cmd, "cd")) {
                if (n > 1) {
                    arg = std.arg(line, 1)
                    std.cd(arg)
                } else {
                    std.cd("/")
                }
            } else if (std.streq(cmd, "pwd")) {
                std.outs(std.pwd())
            } else if (std.streq(cmd, "cat")) {
                if (n > 1) {
                    arg = std.arg(line, 1)
                    std.cat(arg)
                } else {
                    std.out("cat: missing file")
                }
            } else if (std.streq(cmd, "echo")) {
                std.outs(std.tail(line, 1))
            } else if (std.streq(cmd, "uname")) {
                std.outs(std.uname())
            } else if (std.streq(cmd, "whoami")) {
                std.outs(std.whoami())
            } else if (std.streq(cmd, "apps")) {
                std.ls("/Applications")
            } else if (std.streq(cmd, "run") || std.streq(cmd, "app")) {
                if (n > 1) {
                    arg = std.tail(line, 1)
                    std.app(arg)
                } else {
                    std.out("run: missing app name")
                }
            } else {
                std.out("sh: unknown command")
                std.outs(cmd)
            }
        }
    }
    main() //no return
}
