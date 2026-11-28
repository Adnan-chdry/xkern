#!/usr/bin/env python3
"""XC compiler for the XKERN XA v2 stack virtual machine."""

import argparse
import pathlib
import re
import struct
import sys

MAGIC = b"XA\x02\x00"

# Existing opcode numbers are stable; new string/shell opcodes are appended.
OPS = {
    "HALT": 8, "PUSHI": 1, "PUSHS": 2, "POP": 19,
    "ADD": 3, "SUB": 4, "MUL": 5, "DIV": 6, "MOD": 17,
    "NEG": 18, "STORE": 14, "LOAD": 15, "CALL": 12,
    "RET": 13, "OUT": 7, "OUTS": 16, "JMP": 9,
    "JZ": 10, "JNZ": 11, "LT": 20, "LE": 21, "GT": 22,
    "GE": 23, "EQ": 24, "NE": 25, "NOT": 26,
    "IN": 27, "INS": 28, "STREQ": 29, "TOKEN": 30,
    "ARGCOUNT": 31, "LS": 32, "CAT": 33, "CD": 34,
    "PWD": 35, "UNAME": 36, "WHOAMI": 37, "TAIL": 38,
    "APP": 39, "INPASS": 40, "AUTH": 41, "SETUSER": 42,
}


class CompileError(Exception):
    pass


def tokenize(source):
    token_re = re.compile(
        r"(?P<space>\s+)|(?P<comment>//[^\n]*|\#[^\n]*)|"
        r"(?P<string>\"(?:\\.|[^\"\\])*\"|'(?:\\.|[^'\\])*')|"
        r"(?P<number>0[xX][0-9a-fA-F]+|[0-9]+)|"
        r"(?P<ident>[A-Za-z_][A-Za-z0-9_]*)|"
        r"(?P<op>==|!=|<=|>=|&&|\|\||[{}(),;:.=+\-*/%!<>])"
    )
    result = []
    pos = 0
    while pos < len(source):
        match = token_re.match(source, pos)
        if not match:
            raise CompileError(f"unexpected character at offset {pos}: {source[pos]!r}")
        pos = match.end()
        kind = match.lastgroup
        if kind not in ("space", "comment"):
            result.append((kind, match.group()))
    result.append(("eof", "<eof>"))
    return result


class Parser:
    def __init__(self, tokens):
        self.tokens = tokens
        self.pos = 0

    def peek(self, value=None):
        token = self.tokens[self.pos]
        return token[1] == value if value is not None else token

    def take(self, value=None):
        token = self.tokens[self.pos]
        if value is not None and token[1] != value:
            raise CompileError(f"expected {value!r}, got {token[1]!r}")
        self.pos += 1
        return token

    def accept(self, value):
        if self.peek(value):
            self.pos += 1
            return True
        return False

    def identifier(self):
        kind, value = self.take()
        if kind != "ident":
            raise CompileError(f"expected identifier, got {value!r}")
        return value

    def type_spec(self, default="int"):
        if self.peek("int") or self.peek("string"):
            return self.take()[1]
        return default

    def parse(self):
        functions = []
        while not self.peek()[0] == "eof":
            if self.accept("import"):
                while not self.peek(";") and not self.peek()[0] == "eof":
                    self.pos += 1
                self.accept(";")
                continue
            self.accept("func")
            returns = self.type_spec("int")
            name = self.identifier()
            self.take("(")
            params = []
            if not self.peek(")"):
                while True:
                    typ = self.type_spec("int")
                    params.append((typ, self.identifier()))
                    if not self.accept(","):
                        break
            self.take(")")
            functions.append({"name": name, "returns": returns,
                              "params": params, "body": self.block()})
        if not functions:
            raise CompileError("source must define at least one function")
        names = [f["name"] for f in functions]
        if len(names) != len(set(names)):
            raise CompileError("duplicate function definition")
        if "main" not in names:
            raise CompileError("source must define main()")
        return functions

    def block(self):
        self.take("{")
        statements = []
        while not self.peek("}"):
            if self.peek()[0] == "eof":
                raise CompileError("unterminated function body")
            statements.append(self.statement())
        self.take("}")
        return statements

    def statement(self):
        if self.accept("{"):
            self.pos -= 1
            return ("block", self.block())
        if self.peek("int") or self.peek("string"):
            typ = self.take()[1]
            name = self.identifier()
            value = self.expression() if self.accept("=") else None
            self.accept(";")
            return ("decl", typ, name, value)
        if self.accept("return"):
            value = None if self.peek(";") or self.peek("}") else self.expression()
            self.accept(";")
            return ("return", value)
        if self.accept("if"):
            self.take("(")
            cond = self.expression()
            self.take(")")
            yes = self.statement()
            no = self.statement() if self.accept("else") else None
            return ("if", cond, yes, no)
        if self.accept("while"):
            self.take("(")
            cond = self.expression()
            self.take(")")
            return ("while", cond, self.statement())
        if self.peek()[0] == "ident" and self.tokens[self.pos + 1][1] == "=":
            name = self.identifier()
            self.take("=")
            value = self.expression()
            self.accept(";")
            return ("assign", name, value)
        value = self.expression()
        self.accept(";")
        return ("expr", value)

    def expression(self, min_prec=1):
        if self.accept("-"):
            left = ("unary", "-", self.expression(7))
        elif self.accept("!"):
            left = ("unary", "!", self.expression(7))
        else:
            left = self.primary()
        precedences = {"||": 1, "&&": 2, "==": 3, "!=": 3,
                       "<": 4, "<=": 4, ">": 4, ">=": 4,
                       "+": 5, "-": 5, "*": 6, "/": 6, "%": 6}
        while self.peek()[1] in precedences and precedences[self.peek()[1]] >= min_prec:
            op = self.take()[1]
            right = self.expression(precedences[op] + 1)
            left = ("binary", op, left, right)
        return left

    def primary(self):
        kind, value = self.take()
        if kind == "number":
            return ("number", int(value, 0))
        if kind == "string":
            quote = value[0]
            body = value[1:-1]
            body = bytes(body, "utf-8").decode("unicode_escape")
            return ("string", body)
        if value == "(":
            expr = self.expression()
            self.take(")")
            return expr
        if kind == "ident":
            name = value
            if self.accept("."):
                name += "." + self.identifier()
            if self.accept("("):
                args = []
                if not self.peek(")"):
                    while True:
                        args.append(self.expression())
                        if not self.accept(","):
                            break
                self.take(")")
                return ("call", name, args)
            return ("name", name)
        raise CompileError(f"unexpected token in expression: {value!r}")


class FunctionCompiler:
    def __init__(self, function, functions, strings):
        self.function = function
        self.functions = functions
        self.strings = strings
        self.code = bytearray()
        self.locals = {}
        self.local_types = {}
        self.fixups = {}
        for typ, param in function["params"]:
            self.local(param, typ)

    def emit(self, name):
        self.code.append(OPS[name])

    def emit_u32(self, value):
        self.code.extend(struct.pack("<I", value))

    def emit_s32(self, value):
        self.code.extend(struct.pack("<i", value))

    def local(self, name, typ="int"):
        if name not in self.locals:
            self.locals[name] = len(self.locals)
            self.local_types[name] = typ
        elif self.local_types[name] != typ:
            raise CompileError(f"{name!r} is already declared as "
                               f"{self.local_types[name]}")
        return self.locals[name]

    @staticmethod
    def require(actual, expected, what):
        if actual != expected:
            raise CompileError(f"{what}: expected {expected}, got {actual}")

    def jump(self, op):
        self.emit(op)
        at = len(self.code)
        self.emit_u32(0)
        return at

    def patch(self, at, target):
        struct.pack_into("<I", self.code, at, target)
        self.fixups[at] = target

    def push_str(self, value):
        self.emit("PUSHS")
        self.emit_u32(self.strings.add(value))

    def expr(self, node):
        kind = node[0]
        if kind == "number":
            self.emit("PUSHI")
            self.emit_s32(node[1])
            return "int"
        if kind == "string":
            self.push_str(node[1])
            return "string"
        if kind == "name":
            if node[1] not in self.locals:
                raise CompileError(f"unknown local {node[1]!r} in {self.function['name']}")
            self.emit("LOAD")
            self.emit_u32(self.locals[node[1]])
            return self.local_types[node[1]]
        if kind == "unary":
            typ = self.expr(node[2])
            self.require(typ, "int", f"unary {node[1]}")
            self.emit("NEG" if node[1] == "-" else "NOT")
            return "int"
        if kind == "binary":
            op, left, right = node[1:]

            if op in ("&&", "||"):
                self.require(self.expr(left), "int", f"left side of {op}")
                skip = self.jump("JZ" if op == "&&" else "JNZ")
                self.require(self.expr(right), "int", f"right side of {op}")
                end = self.jump("JMP")
                self.patch(skip, len(self.code))
                self.emit("PUSHI")
                self.emit_s32(1 if op == "||" else 0)
                self.patch(end, len(self.code))
                return "int"

            left_t = self.expr(left)
            right_t = self.expr(right)
            if op in ("==", "!=") and left_t == right_t == "string":
                self.emit("STREQ")
                if op == "!=":
                    self.emit("NOT")
                return "int"
            self.require(left_t, "int", f"left side of {op}")
            self.require(right_t, "int", f"right side of {op}")
            opcode = {"+": "ADD", "-": "SUB", "*": "MUL", "/": "DIV",
                      "%": "MOD", "<": "LT", "<=": "LE", ">": "GT",
                      ">=": "GE", "==": "EQ", "!=": "NE"}.get(op)
            if opcode is None:
                raise CompileError(f"unsupported operator {op!r}")
            self.emit(opcode)
            return "int"
        if kind == "call":
            return self.call(node[1], node[2])
        raise CompileError(f"unsupported expression node {kind}")

    def call(self, name, args):
        if name == "std.out":
            if len(args) != 1:
                raise CompileError("std.out expects exactly one argument")
            typ = self.expr(args[0])
            self.emit("OUTS" if typ == "string" else "OUT")
            self.emit("PUSHI")
            self.emit_s32(0)
            return "int"

        if name in ("std.outs", "std.echo"):
            if len(args) != 1:
                raise CompileError(f"{name} expects exactly one string")
            self.require(self.expr(args[0]), "string", name)
            self.emit("OUTS")
            self.emit("PUSHI")
            self.emit_s32(0)
            return "int"

        if name in ("std.in", "std.ins", "std.inpass"):
            if len(args) > 1:
                raise CompileError(f"{name} takes at most one prompt argument")
            if args:
                self.require(self.expr(args[0]), "string", f"{name} prompt")
            else:
                self.push_str("")
            self.emit({"std.in": "IN", "std.ins": "INS",
                       "std.inpass": "INPASS"}[name])
            return "int" if name == "std.in" else "string"

        if name == "std.auth":
            if len(args) != 2:
                raise CompileError("std.auth expects a user and a password")
            self.require(self.expr(args[0]), "string", "std.auth user")
            self.require(self.expr(args[1]), "string", "std.auth password")
            self.emit("AUTH")
            return "int"

        if name == "std.setuser":
            if len(args) != 1:
                raise CompileError("std.setuser expects one user name")
            self.require(self.expr(args[0]), "string", "std.setuser user")
            self.emit("SETUSER")
            return "int"

        if name == "std.streq":
            if len(args) != 2:
                raise CompileError("std.streq expects two strings")
            self.require(self.expr(args[0]), "string", "std.streq left")
            self.require(self.expr(args[1]), "string", "std.streq right")
            self.emit("STREQ")
            return "int"

        if name in ("std.arg", "std.tail"):
            if len(args) != 2:
                raise CompileError(f"{name} expects a line and an index")
            self.require(self.expr(args[0]), "string", f"{name} line")
            self.require(self.expr(args[1]), "int", f"{name} index")
            self.emit("TOKEN" if name == "std.arg" else "TAIL")
            return "string"

        if name == "std.argc":
            if len(args) != 1:
                raise CompileError("std.argc expects one line")
            self.require(self.expr(args[0]), "string", "std.argc line")
            self.emit("ARGCOUNT")
            return "int"

        if name in ("std.ls", "std.cat", "std.cd"):
            if len(args) > 1:
                raise CompileError(f"{name} takes at most one path")
            if args:
                self.require(self.expr(args[0]), "string", f"{name} path")
            else:
                self.push_str("")
            self.emit({"std.ls": "LS", "std.cat": "CAT", "std.cd": "CD"}[name])
            return "int"

        if name in ("std.pwd", "std.uname", "std.whoami"):
            if args:
                raise CompileError(f"{name} takes no arguments")
            self.emit({"std.pwd": "PWD", "std.uname": "UNAME",
                       "std.whoami": "WHOAMI"}[name])
            return "string"

        if name in ("std.app", "std.run"):
            if len(args) != 1:
                raise CompileError(f"{name} expects one app path")
            self.require(self.expr(args[0]), "string", f"{name} path")
            self.emit("APP")
            return "int"

        if name == "std.exit":
            if len(args) > 1:
                raise CompileError("std.exit takes at most one status")
            if args:
                self.require(self.expr(args[0]), "int", "std.exit status")
            else:
                self.emit("PUSHI")
                self.emit_s32(0)
            self.emit("HALT")
            self.emit("PUSHI")
            self.emit_s32(0)
            return "int"

        if name not in self.functions:
            raise CompileError(f"unknown function {name!r}")
        target = self.functions[name]
        if len(args) != len(target["params"]):
            raise CompileError(f"{name} expects {len(target['params'])} args, "
                               f"got {len(args)}")
        for arg, (expected, _) in zip(args, target["params"]):
            self.require(self.expr(arg), expected, f"{name} argument")
        self.emit("CALL")
        self.emit_u32(target["index"])
        self.emit_u32(len(args))
        return target["returns"]

    def stmt(self, statement):
        kind = statement[0]
        if kind == "block":
            for child in statement[1]:
                self.stmt(child)
        elif kind == "decl":
            _, typ, name, value = statement
            index = self.local(name, typ)
            if value is not None:
                self.require(self.expr(value), typ, f"declaration of {name}")
                self.emit("STORE")
                self.emit_u32(index)
        elif kind == "assign":
            _, name, value = statement
            if name not in self.locals:
                raise CompileError(f"assignment to undeclared local {name!r}")
            self.require(self.expr(value), self.local_types[name],
                         f"assignment to {name}")
            self.emit("STORE")
            self.emit_u32(self.locals[name])
        elif kind == "expr":
            self.expr(statement[1])
            self.emit("POP")
        elif kind == "return":
            if statement[1] is None:
                typ = "int"
                self.emit("PUSHI")
                self.emit_s32(0)
            else:
                typ = self.expr(statement[1])
            self.require(typ, self.function["returns"],
                         f"return from {self.function['name']}")
            self.emit("RET")
        elif kind == "if":
            _, cond, yes, no = statement
            self.require(self.expr(cond), "int", "if condition")
            false_jump = self.jump("JZ")
            self.stmt(yes)
            if no is not None:
                end_jump = self.jump("JMP")
                self.patch(false_jump, len(self.code))
                self.stmt(no)
                self.patch(end_jump, len(self.code))
            else:
                self.patch(false_jump, len(self.code))
        elif kind == "while":
            _, cond, body = statement
            self.require(self.expr(cond), "int", "while condition")
            loop_start = len(self.code)
            end_jump = self.jump("JZ")
            self.stmt(body)
            back = self.jump("JMP")
            self.patch(back, loop_start)
            self.patch(end_jump, len(self.code))
        else:
            raise CompileError(f"unsupported statement {kind}")


class StringTable:
    def __init__(self):
        self.items = []

    def add(self, value):
        if value not in self.items:
            self.items.append(value)
        return self.items.index(value)


def compile_source(source):
    functions = Parser(tokenize(source)).parse()
    table = {}
    for i, f in enumerate(functions):
        table[f["name"]] = {"index": i, "argc": len(f["params"]),
                            "params": f["params"], "returns": f["returns"]}
    strings = StringTable()
    compiled = []
    vars_table = []
    for function in functions:
        compiler = FunctionCompiler(function, table, strings)
        for statement in function["body"]:
            compiler.stmt(statement)
        if not compiler.code or compiler.code[-1] != OPS["RET"]:
            compiler.emit("PUSHI")
            compiler.emit_s32(0)
            compiler.emit("RET")
        function["locals"] = len(compiler.locals)
        function["compiled"] = compiler.code
        function["fixups"] = compiler.fixups
        function["local_names"] = list(compiler.locals)
        vars_table.extend(f"{function['name']}.{name}" for name in compiler.locals)
        compiled.append(function)

    code = bytearray()
    for function in compiled:
        function["offset"] = len(code)
        for at, target in function["fixups"].items():
            struct.pack_into("<I", function["compiled"], at, target + function["offset"])
        code.extend(function["compiled"])
    main = next(f for f in compiled if f["name"] == "main")
    if main["params"] or main["returns"] != "int":
        raise CompileError("main() must be int main() with no parameters")

    out = bytearray(MAGIC)
    out.extend(struct.pack("<IIIII", 0, len(strings.items), len(vars_table),
                           len(compiled), main["offset"]))
    for value in strings.items:
        encoded = value.encode("utf-8")
        if len(encoded) > 65535:
            raise CompileError("string literal exceeds 65535 UTF-8 bytes")
        out.extend(struct.pack("<H", len(encoded)))
        out.extend(encoded)
    for name in vars_table:
        encoded = name.encode("utf-8")
        out.extend(struct.pack("<H", len(encoded)))
        out.extend(encoded)
    for function in compiled:
        encoded = function["name"].encode("utf-8")
        out.extend(struct.pack("<H", len(encoded)))
        out.extend(encoded)
        out.extend(struct.pack("<III", function["offset"], len(function["params"]),
                               function["locals"]))
    out.extend(code)
    return bytes(out)


def main(argv=None):
    parser = argparse.ArgumentParser(description="Compile XC source to XKERN XA v2 bytecode")
    parser.add_argument("source", type=pathlib.Path)
    parser.add_argument("output", type=pathlib.Path)
    args = parser.parse_args(argv)
    try:
        image = compile_source(args.source.read_text(encoding="utf-8"))
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_bytes(image)
    except (OSError, CompileError, UnicodeError) as exc:
        print(f"xc: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
