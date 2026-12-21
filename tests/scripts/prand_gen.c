///////////////////////////////////////////////////////////////////////////////////
// File : prand_gen.c
// Contains: pseudo random data generator.
//
// Written by: Jean-François DEL NERO
///////////////////////////////////////////////////////////////////////////////////

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdint.h>

#define WORK_BUFFER_SIZE 64*1024

static uint32_t xorshift32(uint32_t state)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;

	return state;
}

int isOption(int argc, char* argv[],char * paramtosearch,char * argtoparam)
{
	int param=1;
	int i,j;

	char option[512];

	memset(option,0,sizeof(option));

	while(param<=argc)
	{
		if(argv[param])
		{
			if(argv[param][0]=='-')
			{
				memset(option,0,sizeof(option));

				j=0;
				i=1;
				while( argv[param][i] && argv[param][i]!=':' && ( j < (sizeof(option) - 1)) )
				{
					option[j]=argv[param][i];
					i++;
					j++;
				}

				if( !strcmp(option,paramtosearch) )
				{
					if(argtoparam)
					{
						argtoparam[0] = 0;

						if(argv[param][i]==':')
						{
							i++;
							j=0;
							while( argv[param][i] && j < (512 - 1) )
							{
								argtoparam[j]=argv[param][i];
								i++;
								j++;
							}
							argtoparam[j]=0;
							return 1;
						}
						else
						{
							return -1;
						}
					}
					else
					{
						return 1;
					}
				}
			}
		}
		param++;
	}

	return 0;
}

int main (int argc, char ** argv)
{
	FILE * out_file;
	unsigned char work_buffer[WORK_BUFFER_SIZE];
	int i,di;
	unsigned char c;
	int ret;
	char temp[512];

	char dictionary[256];
	int dictionary_size;
	char outfile[512];
	int num_of_bytes;
	uint32_t rand_state;


	out_file = NULL;

	num_of_bytes = 0;
	ret = 0;

	rand_state = 0xCE3527BC;

	fprintf(stderr,"Pseudo random data generator V0.1\n(c)Jean-François DEL NERO / HxC2001\n\n");

	if(argc>2)
	{
		if(isOption(argc,argv,"out_size",(char*)&temp)>0)
		{
			num_of_bytes = atoi(temp);
		}

		outfile[0] = '\0';
		if(isOption(argc,argv,"outfile",(char*)&outfile)>0)
		{
		}

		if(isOption(argc,argv,"seed_str",(char*)&temp)>0)
		{
			i = 0;
			while(temp[i])
			{
				rand_state += temp[i];
				i++;
			}

			if(!rand_state)
				rand_state--;
		}

		// Prepare dictionary
		dictionary_size = 0;
		for(c='a';c<='z';c++)
		{
			dictionary[dictionary_size++] = c;
		}

		dictionary[dictionary_size++] = ' ';
		dictionary[dictionary_size++] = '_';
		dictionary[dictionary_size++] = '!';
		dictionary[dictionary_size++] = '?';
		dictionary[dictionary_size++] = '@';
		dictionary[dictionary_size++] = '&';
		dictionary[dictionary_size++] = '\n';

		for(c='A';c<='Z';c++)
		{
			dictionary[dictionary_size++] = c;
		}

		for(c='0';c<='9';c++)
		{
			dictionary[dictionary_size++] = c;
		}

		if(isOption(argc,argv,"type",(char*)&temp)>0)
		{
			if( !strcmp(temp,"bin") )
			{
				dictionary_size = 0;
				for(i=0;i<256;i++)
				{
					dictionary[dictionary_size++] = i;
				}
			}
		}

		out_file = stdout;

		if(strlen(outfile))
			out_file = fopen(outfile, "wb");

		if(out_file)
		{
			for(i=0;i<num_of_bytes;i++)
			{
				if( !(i & (sizeof(work_buffer)-1)) && i )
				{
					fwrite( work_buffer, sizeof(work_buffer), 1, out_file );
				}

				di = ( rand_state + (rand_state >> 8) + (rand_state >> 16) + (rand_state >> 24) ) % dictionary_size;

				work_buffer[i&(sizeof(work_buffer)-1)] = dictionary[di];

				rand_state = xorshift32(rand_state);
			}

			if( i & (sizeof(work_buffer)-1) )
			{
				fwrite( work_buffer, i & (sizeof(work_buffer)-1), 1, out_file );
			}
			else
			{
				if( i )
					fwrite( work_buffer, sizeof(work_buffer), 1, out_file );
			}

			fclose(out_file);
			out_file = NULL;
		}
		else
			ret = -1;
	}
	else
	{
		fprintf( stderr, "Syntax example: %s -seed_str:\"seed_123\" -outfile:\"file.txt\" -out_size:3456\n", argv[0] );
		fprintf( stderr, "Syntax example: %s -seed_str:\"seed_789\" -outfile:\"file.bin\" -out_size:8000 -type:bin\n", argv[0] );
	}

	exit(ret);
}
