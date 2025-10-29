import os
import sys

def read_data(file_name):
    f = open(file_name,'rb')
    data = f.read()
    f.close()
    return data

def merge_file(offset,file_name,ilen,des_file):

    f = open(des_file, 'wb')
    len = 0
    for i in range(ilen):
        #print("------------- %x %x %x"%(offset[i],len,(offset[i] - len)))
        if offset[i] > len:
            for j in range((offset[i] - len)):
                f.write(b'\xff')
            len = offset[i]
        #print(file_name[i],i,"0x%x 0x%x"%(offset[i],len))

        data = read_data(file_name[i])
        f.write(data)
        len += os.path.getsize(file_name[i])
    f.close()
    #print(len,os.path.getsize(des_file))

if __name__ == '__main__':
    #print(len(sys.argv))
    file_offset = []
    file_name = []
    des_file = str(sys.argv[len(sys.argv)-1])
    #print(des_file)
    for i in range(1,len(sys.argv)-1):
        if (i%2 == 1):

            file_offset.append(int(sys.argv[i],16))
            #print("offset ", file_offset[int((i-1)/2)], "\n")
        else:
            file_name.append(str(sys.argv[i]))
            #print("file_name ", file_name[int((i-1)/2)], "\n")


    merge_file(file_offset, file_name,len(file_offset),des_file)