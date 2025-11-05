import os
import sys
import subprocess
import re


if __name__ == '__main__':
    if len(sys.argv) > 1:
        version = str(sys.argv[len(sys.argv)-1])
        des_file_name = "air_conditioner_" + version + "_esp32c3" + ".bin"
        des_ota_file_name = "air_conditioner_" + version + "_esp32c3" + "_ota.bin"
        des_elf_file_name = "air_conditioner_" + version + "_esp32c3" + ".elf"

    else:
        with open("./components/dev_info/dev_info.h", "r", encoding="utf-8") as f:
            for line in f:
                if 'FIRM_VERSION' in line:
                    s = re.search(r"[\"](.*?)[\"]", line)
                    if s is not None:
                        version = s.group()
                        version = version.replace('\"', '')
                        des_file_name = "air_conditioner_" + version + "_esp32c3" + ".bin"
                        des_ota_file_name = "air_conditioner_" + version + "_esp32c3" + "_ota.bin"
                        des_elf_file_name = "air_conditioner_" + version + "_esp32c3" + ".elf"
                    else:
                        f.close()
                        exit()
                    break
            f.close()
    print(des_ota_file_name,des_elf_file_name,"\r\n")
    des_dir = "./AppBuild/firmware"


    modlines = []
    with open("./components/dev_info/dev_info.h", "r", encoding="utf-8") as f:
        for line in f:
            if 'FIRM_VERSION' in line:
                modlines.append('#define FIRM_VERSION        ' + '\"'+version+'\"' +'\n')
            else:
                modlines.append(line)
    with open("./components/dev_info/dev_info.h", "w", encoding="utf-8") as f_w:
        for line in modlines:
            f_w.write(line)
    with open("./os-release", "w", encoding="utf-8") as f:
        f.write(version)

    if os.path.exists(des_dir) is not True:
        os.makedirs(des_dir)


    '''
    p = subprocess.call(["idf.py","build"],shell = True,stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    for line in p.stdout.readlines():
        print(line)
    retval = p.wait()
    print(retval)
    '''
    pycmd = ""
    idf_path = os.getenv('IDF_PATH')
    output = os.system('python3 --version')
    if str(output).find("Python 3") > 0:
        pycmd = "python3"
        res = subprocess.Popen('python3 '+idf_path +'/tools/idf.py build',shell=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    else:
        pycmd = "python"
        res = subprocess.Popen('python '+idf_path +'/tools/idf.py build',shell=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)

    obj_str = "--flash_freq 80m"
    temp = ''
    for line in res.stdout.readlines():
        start = str(line).find(obj_str)
        if start > 0:
            end = str(line).find("\\r\\n")
            if end < 0:
                end = str(line).find("\\n")
                if end < 0:
                    end = len(str(line))
            #print("start:",start+len(obj_str), "\r\n")
            #print("end:",end,"\r\n")
            temp = str(line)[(start+len(obj_str)):end]
        print(line)

    res.stdout.close()
    temp = temp.replace('\\\\','/')
    if os.path.exists(des_dir+'/'+des_file_name) is True:
        os.remove(des_dir+'/'+des_file_name)
    if os.path.exists(des_dir+'/'+des_ota_file_name) is True:
        os.remove(des_dir+'/'+des_ota_file_name)
    if os.path.exists(des_dir+'/'+des_elf_file_name) is True:
        os.remove(des_dir+'/'+des_elf_file_name)
    #print(temp)
    '''
    temp = ' '.join(temp.split())
    cmd_list = re.split('\s+',temp)
    temp = ""
    for i in range(len(cmd_list)):
        temp = temp + "\"" + cmd_list[i] + "\"" + " "
    '''
    cmd = f'{pycmd} ./file_merge_to_bin.py {temp} "{des_dir}/{des_file_name}"'
    res = subprocess.Popen(cmd,shell=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    for line in res.stdout.readlines():
        print(line)
    res.stdout.close()

    objstr = ''
    with open("CMakeLists.txt", "r", encoding="utf-8") as f:
        s = f.read()
        s = re.findall(r"[(](.*?)[)]", s)
        objstr = s[s.__len__() - 1]
        print(objstr)
    obj_elf_name  = objstr +'.elf'
    obj_bin_name = objstr +'.bin'

    with open(des_dir+'/'+des_ota_file_name, "wb") as f:
        r_f = open("build/"+obj_bin_name,'rb')
        data = r_f.read()
        f.write(data)
        r_f.close()
    with open(des_dir+'/'+des_elf_file_name, "wb") as f:
        r_f = open("build/"+obj_elf_name,'rb')
        data = r_f.read()
        f.write(data)
        r_f.close()
