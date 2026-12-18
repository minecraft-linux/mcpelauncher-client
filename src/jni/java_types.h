#pragma once

#include <fake-jni/fake-jni.h>

class File : public FakeJni::JObject {
public:
    DEFINE_CLASS_NAME("java/io/File")

    std::string path;

    explicit File(std::string path) : path(std::move(path)) {
    }

    std::shared_ptr<FakeJni::JString> getPath() {
        return std::make_shared<FakeJni::JString>(path.c_str());
    }
};

class Debug : public FakeJni::JObject {
public:
    DEFINE_CLASS_NAME("android/os/Debug")
    static FakeJni::JBoolean isDebuggerConnected() { return false; }
    static FakeJni::JBoolean waitingForDebugger() { return false; }
};

class BoxInteger : public FakeJni::JObject {
public:
    DEFINE_CLASS_NAME("java/lang/Integer")
    FakeJni::JInt value;
    explicit BoxInteger(FakeJni::JInt value) : value(value) {}
    FakeJni::JInt intValue() { return value; }
};

class BoxShort : public FakeJni::JObject {
public:
    DEFINE_CLASS_NAME("java/lang/Short")
    FakeJni::JShort value;
    explicit BoxShort(FakeJni::JShort value) : value(value) {}
    FakeJni::JShort shortValue() { return value; }
};

class BoxByte : public FakeJni::JObject {
public:
    DEFINE_CLASS_NAME("java/lang/Byte")
    FakeJni::JByte value;
    explicit BoxByte(FakeJni::JByte value) : value(value) {}
    FakeJni::JByte byteValue() { return value; }
};

class BoxCharacter : public FakeJni::JObject {
public:
    DEFINE_CLASS_NAME("java/lang/Character")
    FakeJni::JChar value;
    explicit BoxCharacter(FakeJni::JChar value) : value(value) {}
    FakeJni::JChar charValue() { return value; }
};

class BoxBoolean : public FakeJni::JObject {
public:
    DEFINE_CLASS_NAME("java/lang/Boolean")
    FakeJni::JBoolean value;
    explicit BoxBoolean(FakeJni::JBoolean value) : value(value) {}
    FakeJni::JBoolean booleanValue() { return value; }
};

class ClassLoader : public FakeJni::JObject {
public:
    DEFINE_CLASS_NAME("java/lang/ClassLoader")

    static std::shared_ptr<ClassLoader> getInstance() {
        static std::shared_ptr<ClassLoader> instance(new ClassLoader);
        return instance;
    }

    std::shared_ptr<FakeJni::JClass> loadClass(std::shared_ptr<FakeJni::JString> str) {
        FakeJni::JniEnvContext context;
        return std::const_pointer_cast<FakeJni::JClass>(
            context.getJniEnv().getVM().findClass(str->asStdString().c_str()));
    }
};
