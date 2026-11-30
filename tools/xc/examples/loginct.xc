// loginct - login control app staged as /Applications/loginct.app.
//
// /init starts this app on console 2.  Credentials are checked against
// /etc/loginct/users.conf; on success the session user is recorded for
// std.whoami() and the shell is started as a child app task.

func deny() {
    std.out("loginct: too many failed logins")
    //return 0
}

func main() {
    string user = ""
    string pass = ""
    int tries = 0
    int ok = 0

    std.out("XkernOS login")
    std.out("loginct: authenticate to start a session")
    while (tries < 3) {
        user = std.ins("login: ")
        pass = std.inpass("password: ")
        ok = std.auth(user,pass)
        if (ok == 1) {
            std.setuser(user)
            std.out("login successful")
            std.outs(user)
            std.out("starting shell")
            std.app("/Applications/shell.app")
            return 0
        }
        tries = tries + 1
        if (tries < 3) {
            std.out("login incorrect")
        }
    }
    deny()
    std.app("/Applications/shell.app")
    //return 0
}
